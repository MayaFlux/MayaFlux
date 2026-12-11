#pragma once

#include "Stages.hpp"

/**
 * @file Blocks.hpp
 * @brief Runs of stages that more than one model is made of.
 */

namespace MayaFlux::Yantra::TensorKernels {

/** @brief Device addresses of one block's weights. A dense weight is [out, in] and a bias or norm [width]. */
struct TransformerWeights {
    uint64_t norm_attention {};
    uint64_t norm_attention_bias {};
    uint64_t query {};
    uint64_t query_bias {};
    uint64_t key {};
    uint64_t key_bias {};
    uint64_t value {};
    uint64_t value_bias {};
    uint64_t output {};
    uint64_t output_bias {};
    uint64_t norm_feed {};
    uint64_t norm_feed_bias {};
    uint64_t expand {};
    uint64_t expand_bias {};
    uint64_t reduce {};
    uint64_t reduce_bias {};
};

/**
 * @brief Append one pre-norm block over buffers.hidden: attention and then a GELU feed forward layer,
 *        each after a layer norm and added back.
 *
 * @param stages Stages to append to.
 * @param weights The block's weights, any layer scale already folded into output and reduce.
 * @param buffers Tokens and scratch.
 * @param width Width of the features.
 * @param heads Attention heads, each width / heads wide.
 * @param expanded Width of the feed forward layer.
 * @param tokens Number of tokens.
 * @param epsilon Layer norm epsilon.
 */
inline void append_transformer_block(std::vector<DependencyStage>& stages, const TransformerWeights& weights,
    const TransformerBuffers& buffers, uint32_t width, uint32_t heads, uint32_t expanded, uint32_t tokens, float epsilon)
{
    const uint32_t head_width = width / heads;
    const float score_scale = 1.0F / std::sqrt(static_cast<float>(head_width));
    const uint64_t hidden = buffers.hidden;
    const auto dense = [&](uint64_t src, uint32_t in, uint64_t weight, uint64_t bias, uint64_t dst, uint32_t out,
                           Activation activation = Activation::None) {
        stages.push_back(linear_stage(in, out, src, weight, bias, dst, tokens, activation));
    };
    const auto norm = [&](uint64_t weight, uint64_t bias) {
        stages.push_back(normalize_stats_stage(hidden, buffers.stats, 1, width, tokens, epsilon));
        stages.push_back(normalize_apply_stage(hidden, buffers.stats, weight, bias, buffers.normed, 1, width, tokens, NormAffine::Along));
    };

    norm(weights.norm_attention, weights.norm_attention_bias);
    dense(buffers.normed, width, weights.query, weights.query_bias, buffers.query, width);
    dense(buffers.normed, width, weights.key, weights.key_bias, buffers.key, width);
    dense(buffers.normed, width, weights.value, weights.value_bias, buffers.value, width);
    stages.push_back(attention_scores_stage(buffers.query, buffers.key, buffers.scores, heads, head_width, tokens, score_scale));
    stages.push_back(softmax_rows_stage(buffers.scores, heads * tokens, tokens));
    stages.push_back(attention_mix_stage(buffers.scores, buffers.value, buffers.query, heads, head_width, tokens));
    dense(buffers.query, width, weights.output, weights.output_bias, buffers.key, width);
    stages.push_back(add_stage(hidden, buffers.key, hidden, width * tokens));

    norm(weights.norm_feed, weights.norm_feed_bias);
    dense(buffers.normed, width, weights.expand, weights.expand_bias, buffers.expanded, expanded, Activation::Gelu);
    dense(buffers.expanded, expanded, weights.reduce, weights.reduce_bias, buffers.key, width);
    stages.push_back(add_stage(hidden, buffers.key, hidden, width * tokens));
}

} // namespace MayaFlux::Yantra::TensorKernels
