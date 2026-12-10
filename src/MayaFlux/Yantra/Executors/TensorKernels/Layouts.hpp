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
/** @brief Invocations of the workgroup that nn_softmax_rows gives each row. */
inline constexpr uint32_t softmax_rows_workgroup = 256;
/** @brief Invocations of the one workgroup nn_lstm_sequence runs in. */
inline constexpr uint32_t lstm_workgroup = 512;
/** @brief Widest hidden state nn_lstm_sequence supports. */
inline constexpr uint32_t lstm_max_hidden = 256;
/** @brief Most workgroups the stages put on one axis; a larger dispatch continues along y. */
inline constexpr uint32_t max_groups_per_axis = 32768;

inline constexpr const char* frame_audio_shader = "nn_frame_audio.comp.spv";
inline constexpr const char* conv1d_shader = "nn_conv1d.comp.spv";
inline constexpr const char* magnitude_shader = "nn_magnitude.comp.spv";
inline constexpr const char* lstm_sequence_shader = "nn_lstm_sequence.comp.spv";
inline constexpr const char* grouped_conv1d_shader = "nn_conv1d_grouped.comp.spv";
inline constexpr const char* normalize_shader = "nn_normalize.comp.spv";
inline constexpr const char* add_shader = "nn_add.comp.spv";
inline constexpr const char* attention_scores_shader = "nn_attention_scores.comp.spv";
inline constexpr const char* softmax_shader = "nn_softmax.comp.spv";
inline constexpr const char* attention_mix_shader = "nn_attention_mix.comp.spv";
inline constexpr const char* map_shader = "nn_map.comp.spv";
inline constexpr const char* reduce_shader = "nn_reduce.comp.spv";
inline constexpr const char* conv2d_shader = "nn_conv2d.comp.spv";
inline constexpr const char* linear_shader = "nn_linear.comp.spv";
inline constexpr const char* softmax_rows_shader = "nn_softmax_rows.comp.spv";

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

/** @brief Push constants of nn_lstm_sequence. */
struct LstmPC {
    uint64_t x;
    uint64_t w_ih;
    uint64_t w_hh;
    uint64_t b_ih;
    uint64_t b_hh;
    uint64_t state;
    uint64_t hs;
    uint32_t steps;
    uint32_t hidden;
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

/** @brief Push constants of nn_add. */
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
    uint32_t heads;
    uint32_t dim;
    uint32_t time;
    float scale;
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
    uint32_t time;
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

static_assert(sizeof(MapPC) == 48);
static_assert(sizeof(ReducePC) == 40);
static_assert(sizeof(Conv1dPC) == 72);
static_assert(sizeof(Conv2dPC) == 88);
static_assert(sizeof(LinearPC) == 48);
static_assert(sizeof(SoftmaxRowsPC) == 16);
static_assert(sizeof(GroupedConv1dPC) == 72);
static_assert(sizeof(NormalizePC) == 64);
static_assert(sizeof(AddPC) == 32);
static_assert(sizeof(AttentionScoresPC) == 40);
static_assert(sizeof(SoftmaxPC) == 24);
static_assert(sizeof(AttentionMixPC) == 40);
static_assert(sizeof(FrameAudioPC) == 32);
static_assert(sizeof(MagnitudePC) == 32);
static_assert(sizeof(LstmPC) == 64);

} // namespace MayaFlux::Yantra::TensorKernels
