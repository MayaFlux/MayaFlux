#pragma once

/**
 * @file Layouts.hpp
 * @brief The push constant layouts of the tensor kernels, their flag bits and limits.
 *
 * This is the interface of the kernels: a layout does not change once
 * released. A kernel that needs different constants is a new kernel with its
 * own struct, and fields are added only by taking a reserved word.
 */

namespace MayaFlux::Yantra::TensorKernels {

/** @brief Invocations per workgroup of the element-wise kernels. */
inline constexpr uint32_t element_workgroup = 64;
/** Rows and columns of one workgroup of the tiled kernels. */
inline constexpr uint32_t tile_extent = 64;
/** @brief Invocations of the workgroup that nn_softmax_rows gives each row. */
inline constexpr uint32_t softmax_rows_workgroup = 256;
/** @brief Invocations of the workgroup nn_recurrent gives each sequence. */
inline constexpr uint32_t recurrent_workgroup = 512;
/** @brief Most workgroups the stages put on one axis; a larger dispatch continues along y. */
inline constexpr uint32_t max_groups_per_axis = 32768;

inline constexpr const char* groups_shader = "nn_groups.comp.spv";
inline constexpr const char* frame_audio_shader = "nn_frame_audio.comp.spv";
inline constexpr const char* conv1d_shader = "nn_conv1d.comp.spv";
inline constexpr const char* magnitude_shader = "nn_magnitude.comp.spv";
inline constexpr const char* grouped_conv1d_shader = "nn_conv1d_grouped.comp.spv";
inline constexpr const char* normalize_shader = "nn_normalize.comp.spv";
inline constexpr const char* normalize_rows_shader = "nn_normalize_rows.comp.spv";
/** Shortest row normalize_stats_stage gives a workgroup of its own. */
inline constexpr uint32_t normalize_long_row = 4096;
/** Most rows that are each given a workgroup when they are shorter, as one token has one row. */
inline constexpr uint32_t normalize_few_rows = 4;
/** Workgroup size of nn_normalize_rows. */
inline constexpr uint32_t normalize_rows_workgroup = 256;
inline constexpr const char* add_shader = "nn_add.comp.spv";
inline constexpr const char* attention_scores_shader = "nn_attention_scores.comp.spv";
inline constexpr const char* attention_scores_tiled_shader = "nn_attention_scores_tiled.comp.spv";
inline constexpr const char* softmax_shader = "nn_softmax.comp.spv";
inline constexpr const char* attention_mix_shader = "nn_attention_mix.comp.spv";
inline constexpr const char* attention_mix_tiled_shader = "nn_attention_mix_tiled.comp.spv";
inline constexpr const char* map_shader = "nn_map.comp.spv";
inline constexpr const char* reduce_shader = "nn_reduce.comp.spv";
inline constexpr const char* conv2d_shader = "nn_conv2d.comp.spv";
inline constexpr const char* conv2d_tiled_shader = "nn_conv2d_tiled.comp.spv";
/** Fewest output channels for which conv2d_stage takes the tiled kernel. */
inline constexpr uint32_t conv2d_tiled_channels = 16;
inline constexpr const char* linear_shader = "nn_linear.comp.spv";
inline constexpr const char* linear_rows_shader = "nn_linear_rows.comp.spv";
/** Workgroup size of nn_linear_rows. */
inline constexpr uint32_t linear_rows_workgroup = 64;
/** Most columns linear_stage gives nn_linear_rows, which is made for no more. */
inline constexpr uint32_t linear_few_columns = 4;
inline constexpr const char* softmax_rows_shader = "nn_softmax_rows.comp.spv";
inline constexpr const char* columns_shader = "nn_columns.comp.spv";
inline constexpr const char* resize_shader = "nn_resize.comp.spv";
inline constexpr const char* bin_expectation_shader = "nn_bin_expectation.comp.spv";
inline constexpr const char* feature_sum_shader = "nn_feature_sum.comp.spv";
inline constexpr const char* feature_departure_shader = "nn_feature_departure.comp.spv";
inline constexpr const char* max_pool_shader = "nn_max_pool.comp.spv";
inline constexpr const char* pixel_shuffle_shader = "nn_pixel_shuffle.comp.spv";
inline constexpr const char* rotate_shader = "nn_rotate.comp.spv";
inline constexpr const char* sample_points_shader = "nn_sample_points.comp.spv";
inline constexpr const char* grid_sample_shader = "nn_grid_sample.comp.spv";
inline constexpr const char* largest_shader = "nn_largest.comp.spv";
inline constexpr const char* refine_peaks_shader = "nn_refine_peaks.comp.spv";
inline constexpr const char* deform_attention_shader = "nn_deform_attention.comp.spv";
inline constexpr const char* permute_shader = "nn_permute.comp.spv";
inline constexpr const char* combine_shader = "nn_combine.comp.spv";
inline constexpr const char* positions_shader = "nn_positions.comp.spv";
inline constexpr const char* lookup_shader = "nn_lookup.comp.spv";
inline constexpr const char* recurrent_shader = "nn_recurrent.comp.spv";
inline constexpr const char* conv_transpose_shader = "nn_conv_transpose.comp.spv";
inline constexpr const char* pad_shader = "nn_pad.comp.spv";
inline constexpr const char* scan_shader = "nn_scan.comp.spv";
inline constexpr const char* sort_shader = "nn_sort.comp.spv";
inline constexpr const char* gather_shader = "nn_gather.comp.spv";
inline constexpr const char* scatter_shader = "nn_scatter.comp.spv";
inline constexpr const char* fourier_shader = "nn_fourier.comp.spv";
inline constexpr const char* fourier_pass_shader = "nn_fourier_pass.comp.spv";
inline constexpr const char* conv3d_shader = "nn_conv3d.comp.spv";
inline constexpr const char* pool_shader = "nn_pool.comp.spv";

/** @brief nn_conv1d flag bit: add the bias. */
inline constexpr uint32_t conv1d_flag_bias = 1;
/** @brief nn_conv1d flag bit: apply ReLU to the input. */
inline constexpr uint32_t conv1d_flag_relu_input = 2;
/** @brief nn_conv1d and nn_conv1d_grouped flag bits 2 and 3: the output activation, 0 none, 1 ReLU, 2 sigmoid, 3 GELU. */
inline constexpr uint32_t conv1d_activation_shift = 2;

/** @brief nn_normalize flag bit: write the normalised values instead of measuring the rows. */
inline constexpr uint32_t normalize_flag_apply = 1;
/** @brief nn_normalize flag bit: multiply by weight and add bias. */
inline constexpr uint32_t normalize_flag_affine = 2;
/** @brief nn_normalize flag bit: weight and bias are indexed by the outer index instead of the position along extent. */
inline constexpr uint32_t normalize_flag_affine_outer = 4;
/** @brief nn_normalize flag bit: take the mean for 0. */
inline constexpr uint32_t normalize_flag_keeps_mean = 32;
/** @brief nn_normalize flag bits 3 and 4: the output activation, 0 none, 3 GELU. */
inline constexpr uint32_t normalize_activation_shift = 3;

/** @brief Push constants of nn_conv1d. */
struct Conv1dPC {
    uint64_t src;
    uint64_t weights;
    uint64_t bias;
    uint64_t dst;
    uint32_t batch;
    uint32_t c_in;
    uint32_t t_in;
    uint32_t c_out;
    uint32_t t_out;
    uint32_t kernel_size;
    uint32_t stride;
    uint32_t pad;
    uint32_t flags;
    uint32_t dilation;
};

/** @brief Push constants of nn_conv2d. Flags are those of nn_conv1d: bit 0 adds the bias, bits 2 and 3 pick the output activation. */
struct Conv2dPC {
    uint64_t src;
    uint64_t weights;
    uint64_t bias;
    uint64_t dst;
    uint32_t batch;
    uint32_t c_in;
    uint32_t h_in;
    uint32_t w_in;
    uint32_t c_out;
    uint32_t h_out;
    uint32_t w_out;
    uint32_t kernel_h;
    uint32_t kernel_w;
    uint32_t stride;
    uint32_t pad;
    uint32_t flags;
    uint32_t dilation;
    uint32_t groups;
    uint32_t stride_w;
    uint32_t pad_w;
    uint32_t dilation_w;
    uint32_t reserved;
};

/** @brief Push constants of nn_linear. Flags are those of nn_conv1d: bit 0 adds the bias, bits 2 and 3 pick the output activation. */
struct LinearPC {
    uint64_t src;
    uint64_t weights;
    uint64_t bias;
    uint64_t dst;
    uint32_t m;
    uint32_t n;
    uint32_t k;
    uint32_t flags;
};

/** @brief Push constants of nn_softmax_rows. */
struct SoftmaxRowsPC {
    uint64_t data;
    uint32_t rows;
    uint32_t extent;
};

/** @brief Push constants of nn_frame_audio. */
struct FrameAudioPC {
    uint64_t samples;
    uint64_t frames;
    uint32_t chunks;
    uint32_t chunk_size;
    uint32_t context;
    uint32_t pad;
};

/** @brief Push constants of nn_magnitude. */
struct MagnitudePC {
    uint64_t src;
    uint64_t dst;
    uint32_t batch;
    uint32_t channels;
    uint32_t time;
    uint32_t reserved;
};

/** @brief Push constants of nn_conv_transpose. Pairs are height then width. */
struct ConvTransposePC {
    uint64_t src;
    uint64_t weights;
    uint64_t bias;
    uint64_t dst;
    uint32_t batch;
    uint32_t c_in;
    uint32_t c_out;
    uint32_t groups;
    std::array<uint32_t, 3> in_extent;
    std::array<uint32_t, 3> out_extent;
    std::array<uint32_t, 3> kernel;
    std::array<uint32_t, 3> stride;
    std::array<uint32_t, 3> pad;
    std::array<uint32_t, 3> dilation;
    uint32_t flags;
    uint32_t reserved;
};

/** @brief Push constants of nn_recurrent. */
struct RecurrentPC {
    uint64_t x;
    uint64_t w_ih;
    uint64_t w_hh;
    uint64_t b_ih;
    uint64_t b_hh;
    uint64_t state;
    uint64_t hs;
    uint64_t w_hr;
    uint32_t steps;
    uint32_t hidden;
    uint32_t width;
    uint32_t flags;
    uint32_t projected;
    uint32_t reserved;
};

/** @brief Push constants of nn_conv1d_grouped. */
struct GroupedConv1dPC {
    uint64_t src;
    uint64_t weights;
    uint64_t bias;
    uint64_t dst;
    uint32_t batch;
    uint32_t c_in;
    uint32_t t_in;
    uint32_t c_out;
    uint32_t t_out;
    uint32_t kernel_size;
    uint32_t stride;
    uint32_t pad;
    uint32_t flags;
    uint32_t groups;
};

/** @brief Push constants of nn_normalize. */
struct NormalizePC {
    uint64_t src;
    uint64_t stats;
    uint64_t weight;
    uint64_t bias;
    uint64_t dst;
    uint32_t outer;
    uint32_t extent;
    uint32_t inner;
    float epsilon;
    uint32_t flags;
    uint32_t reserved;
};

/** @brief Push constants of nn_add and of elements_spec. */
struct AddPC {
    uint64_t a;
    uint64_t b;
    uint64_t dst;
    uint32_t count;
    uint32_t reserved;
};

/** @brief Push constants of nn_attention_scores. */
struct AttentionScoresPC {
    uint64_t q;
    uint64_t k;
    uint64_t scores;
    uint64_t bias;
    uint32_t heads;
    uint32_t dim;
    uint32_t queries;
    uint32_t keys;
    uint32_t group;
    uint32_t flags;
    float scale;
    uint32_t reserved;
};

/** @brief Push constants of nn_softmax. */
struct SoftmaxPC {
    uint64_t data;
    uint32_t outer;
    uint32_t extent;
    uint32_t inner;
    uint32_t reserved;
};

/** @brief Push constants of nn_attention_mix. */
struct AttentionMixPC {
    uint64_t weights;
    uint64_t v;
    uint64_t dst;
    uint32_t heads;
    uint32_t dim;
    uint32_t queries;
    uint32_t keys;
    uint32_t group;
    uint32_t reserved;
};

/** @brief Push constants of nn_map. */
struct MapPC {
    uint64_t src;
    uint64_t dst;
    uint32_t rows;
    uint32_t inner;
    uint32_t src_stride;
    uint32_t dst_stride;
    uint32_t function;
    float scale;
    float shift;
    float first;
    float second;
    uint32_t reserved;
};

/** @brief Push constants of nn_reduce. */
struct ReducePC {
    uint64_t src;
    uint64_t dst;
    uint32_t outer;
    uint32_t extent;
    uint32_t inner;
    uint32_t op;
    float scale;
    uint32_t reserved;
};

/** @brief Push constants of nn_scan. */
struct ScanPC {
    uint64_t src;
    uint64_t carry;
    uint64_t dst;
    uint32_t outer;
    uint32_t extent;
    uint32_t inner;
    uint32_t op;
    uint32_t phase;
    uint32_t places;
};

/** @brief Push constants of nn_sort. */
struct SortPC {
    uint64_t src;
    uint64_t work;
    uint64_t dst;
    uint32_t outer;
    uint32_t extent;
    uint32_t inner;
    uint32_t size;
    uint32_t span;
    uint32_t phase;
    uint32_t flags;
    uint32_t reserved;
};

/** @brief Push constants of nn_gather. */
struct GatherPC {
    uint64_t src;
    uint64_t places;
    uint64_t dst;
    std::array<uint32_t, 4> extent;
    std::array<uint32_t, 4> src_stride;
    std::array<uint32_t, 4> place_stride;
    uint32_t step;
    uint32_t limit;
    uint32_t count;
    uint32_t reserved;
};

/** @brief Push constants of nn_scatter. */
struct ScatterPC {
    uint64_t src;
    uint64_t places;
    uint64_t dst;
    uint64_t owner;
    uint32_t outer;
    uint32_t extent;
    uint32_t inner;
    uint32_t count;
    uint32_t mode;
    uint32_t flags;
};

/** @brief Push constants of nn_fourier. Flags: bit 0 the way back, bit 1 complex values both ways. */
struct FourierPC {
    uint64_t src;
    uint64_t dst;
    uint32_t outer;
    uint32_t extent;
    uint32_t inner;
    uint32_t points;
    uint32_t size;
    uint32_t flags;
};

/** @brief Push constants of nn_fourier_pass. */
struct FourierPassPC {
    uint64_t src;
    uint64_t dst;
    uint64_t filter;
    uint32_t outer;
    uint32_t extent;
    uint32_t inner;
    uint32_t points;
    uint32_t size;
    uint32_t flags;
    uint32_t span;
    uint32_t phase;
};

/** @brief One axis of nn_conv3d and nn_pool: its extents before and after, and how windows lie along it. */
struct WindowAxisPC {
    uint32_t extent;
    uint32_t made;
    uint32_t kernel;
    uint32_t stride;
    uint32_t pad;
    uint32_t dilation;
};

/** @brief Push constants of nn_conv3d. Flags are those of nn_conv1d. */
struct Conv3dPC {
    uint64_t src;
    uint64_t weights;
    uint64_t bias;
    uint64_t dst;
    uint32_t batch;
    uint32_t c_in;
    uint32_t c_out;
    uint32_t groups;
    uint32_t flags;
    WindowAxisPC depth;
    WindowAxisPC height;
    WindowAxisPC width;
    uint32_t reserved;
};

/** @brief Push constants of nn_pool. */
struct PoolPC {
    uint64_t src;
    uint64_t dst;
    uint32_t channels;
    uint32_t flags;
    WindowAxisPC depth;
    WindowAxisPC height;
    WindowAxisPC width;
};

/** @brief Push constants of nn_columns. */
struct ColumnsPC {
    uint64_t src;
    uint64_t addend;
    uint64_t dst;
    uint32_t rows;
    uint32_t count;
    uint32_t src_columns;
    uint32_t dst_columns;
    uint32_t src_offset;
    uint32_t src_step;
    uint32_t dst_offset;
    uint32_t dst_step;
    uint32_t repeat;
    uint32_t period;
};

/** @brief Push constants of nn_resize. */
struct ResizePC {
    uint64_t src;
    uint64_t addend;
    uint64_t dst;
    uint32_t channels;
    uint32_t height;
    uint32_t width;
    uint32_t out_height;
    uint32_t out_width;
    uint32_t flags;
};

/** @brief Push constants of nn_max_pool. */
struct MaxPoolPC {
    uint64_t src;
    uint64_t dst;
    uint32_t channels;
    uint32_t height;
    uint32_t width;
    uint32_t out_height;
    uint32_t out_width;
    uint32_t kernel;
    uint32_t stride;
    uint32_t pad;
};

/** @brief Push constants of nn_pixel_shuffle. */
struct PixelShufflePC {
    uint64_t src;
    uint64_t addend;
    uint64_t dst;
    uint32_t channels;
    uint32_t height;
    uint32_t width;
    uint32_t factor;
    uint32_t flags;
    uint32_t reserved;
};

/** @brief Push constants of nn_rotate. */
struct RotatePC {
    uint64_t src;
    uint64_t cosines;
    uint64_t sines;
    uint64_t dst;
    uint32_t outer;
    uint32_t extent;
    uint32_t inner;
    uint32_t reserved;
};

/** @brief Push constants of nn_sample_points. */
struct SamplePointsPC {
    uint64_t src;
    uint64_t points;
    uint64_t dst;
    uint32_t channels;
    uint32_t height;
    uint32_t width;
    uint32_t count;
};

/** @brief Push constants of nn_grid_sample. flags: bit 0 nearest, bit 1 aligned, bits 2 and 3 the edge. */
struct GridSamplePC {
    uint64_t src;
    uint64_t places;
    uint64_t dst;
    uint32_t batch;
    uint32_t channels;
    uint32_t height;
    uint32_t width;
    uint32_t out_height;
    uint32_t out_width;
    uint32_t flags;
    uint32_t depth;
    uint32_t out_depth;
    uint32_t reserved;
};

/** @brief Push constants of nn_largest. */
struct LargestPC {
    uint64_t src;
    uint64_t dst;
    uint32_t rows;
    uint32_t extent;
    uint32_t keep;
    uint32_t places;
};

/** @brief Push constants of nn_refine_peaks. */
struct RefinePeaksPC {
    uint64_t scores;
    uint64_t points;
    uint64_t dst;
    uint32_t rows;
    uint32_t height;
    uint32_t width;
    uint32_t reserved;
};

/** @brief Push constants of nn_deform_attention. */
struct DeformAttentionPC {
    uint64_t value;
    uint64_t offsets;
    uint64_t logits;
    uint64_t reference;
    uint64_t dst;
    uint32_t heads;
    uint32_t dim;
    uint32_t queries;
    uint32_t values;
    uint32_t levels;
    uint32_t points;
    std::array<uint32_t, 8> extent;
};

/** @brief Push constants of nn_bin_expectation. */
struct BinExpectationPC {
    uint64_t src;
    uint64_t dst;
    uint32_t bins;
    uint32_t count;
    float first;
    float step_size;
    float floor_weight;
    uint32_t reserved;
};

/** @brief Push constants of nn_feature_sum. */
struct FeatureSumPC {
    uint64_t src;
    uint64_t sum;
    uint32_t channels;
    uint32_t count;
    uint32_t stride;
    uint32_t first;
};

/** @brief Push constants of nn_feature_departure. */
struct FeatureDeparturePC {
    uint64_t src;
    uint64_t sum;
    uint64_t dst;
    uint32_t channels;
    uint32_t width;
    uint32_t height;
    uint32_t stride;
    uint32_t reach;
    uint32_t reserved;
};

/** @brief Push constants of nn_permute. */
struct PermutePC {
    uint64_t src;
    uint64_t dst;
    std::array<uint32_t, 4> extent;
    std::array<uint32_t, 4> stride;
    uint32_t count;
    uint32_t reserved;
};

/** @brief Push constants of nn_combine. */
struct CombinePC {
    uint64_t a;
    uint64_t b;
    uint64_t dst;
    std::array<uint32_t, 4> extent;
    std::array<uint32_t, 4> a_stride;
    std::array<uint32_t, 4> b_stride;
    uint32_t count;
    uint32_t op;
    float value;
    uint32_t reserved;
};

/** @brief Push constants of nn_lookup. */
struct LookupPC {
    uint64_t table;
    uint64_t picks;
    uint64_t dst;
    uint32_t rows;
    uint32_t width;
    uint32_t count;
    uint32_t reserved;
};

/** @brief Push constants of nn_groups. */
struct GroupsPC {
    uint64_t count;
    uint64_t dst;
    uint32_t per_row;
    uint32_t local;
    uint32_t rows;
    uint32_t most_rows;
};

/** @brief Push constants of nn_positions. */
struct PositionsPC {
    uint64_t dst;
    uint32_t count;
    uint32_t reserved;
};

/** @brief Push constants of nn_pad. */
struct PadPC {
    uint64_t src;
    uint64_t dst;
    uint32_t outer;
    uint32_t extent;
    uint32_t inner;
    uint32_t before;
    uint32_t padded;
    uint32_t edge;
    float value;
    uint32_t reserved;
};

/** @brief Push constants of map_spec: the addresses and then the fields of KernelTemplate::StridedMap. */
struct StridedMapPC {
    uint64_t src;
    uint64_t dst;
    uint32_t rows;
    uint32_t inner;
    uint32_t src_stride;
    uint32_t dst_stride;
    float scale;
    float shift;
    float first;
    float second;
};

/** @brief Push constants of combine_spec: the addresses and then the fields of KernelTemplate::StridedPair. */
struct StridedPairPC {
    uint64_t a;
    uint64_t b;
    uint64_t dst;
    std::array<uint32_t, 4> extent;
    std::array<uint32_t, 4> a_stride;
    std::array<uint32_t, 4> b_stride;
    uint32_t count;
    float value;
};

static_assert(sizeof(StridedMapPC) == 48);
static_assert(sizeof(StridedPairPC) == 80);
static_assert(sizeof(CombinePC) == 88);
static_assert(sizeof(GroupsPC) == 32);
static_assert(sizeof(PositionsPC) == 16);
static_assert(sizeof(LookupPC) == 40);
static_assert(sizeof(PadPC) == 48);
static_assert(sizeof(PermutePC) == 56);
static_assert(sizeof(FeatureSumPC) == 32);
static_assert(sizeof(FeatureDeparturePC) == 48);
static_assert(sizeof(BinExpectationPC) == 40);
static_assert(sizeof(ColumnsPC) == 64);
static_assert(sizeof(ResizePC) == 48);
static_assert(sizeof(MaxPoolPC) == 48);
static_assert(sizeof(PixelShufflePC) == 48);
static_assert(sizeof(RotatePC) == 48);
static_assert(sizeof(SamplePointsPC) == 40);
static_assert(sizeof(GridSamplePC) == 64);
static_assert(sizeof(LargestPC) == 32);
static_assert(sizeof(RefinePeaksPC) == 40);
static_assert(sizeof(DeformAttentionPC) == 96);
static_assert(sizeof(MapPC) == 56);
static_assert(sizeof(ReducePC) == 40);
static_assert(sizeof(Conv1dPC) == 72);
static_assert(sizeof(Conv2dPC) == 104);
static_assert(sizeof(LinearPC) == 48);
static_assert(sizeof(SoftmaxRowsPC) == 16);
static_assert(sizeof(GroupedConv1dPC) == 72);
static_assert(sizeof(NormalizePC) == 64);
static_assert(sizeof(AddPC) == 32);
static_assert(sizeof(AttentionScoresPC) == 64);
static_assert(sizeof(SoftmaxPC) == 24);
static_assert(sizeof(AttentionMixPC) == 48);
static_assert(sizeof(FrameAudioPC) == 32);
static_assert(sizeof(MagnitudePC) == 32);
static_assert(sizeof(RecurrentPC) == 88);
static_assert(sizeof(ConvTransposePC) == 128);
static_assert(sizeof(ScanPC) == 48);
static_assert(sizeof(SortPC) == 56);
static_assert(sizeof(GatherPC) == 88);
static_assert(sizeof(ScatterPC) == 56);
static_assert(sizeof(FourierPC) == 40);
static_assert(sizeof(FourierPassPC) == 56);
static_assert(sizeof(Conv3dPC) == 128);
static_assert(sizeof(PoolPC) == 96);

} // namespace MayaFlux::Yantra::TensorKernels
