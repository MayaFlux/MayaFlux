#pragma once

#include "MayaFlux/Yantra/Inference/InferenceGraph.hpp"

/**
 * @file TransformerBlock.hpp
 * @brief The pre-norm transformer block of a vision transformer, as steps of a graph.
 */

namespace MayaFlux::Yantra {

/**
 * @struct TransformerBlock
 * @brief The weights of one pre-norm block, each a weight and its bias.
 */
struct TransformerBlock {
    using Layer = std::array<InferenceGraph::Weight, 2>;

    Layer norm_attention;
    Layer query;
    Layer key;
    Layer value;
    Layer output;
    Layer norm_feed;
    Layer expand;
    Layer reduce;
};

/** @brief Layer normalisation of every token of [..., width, tokens]. */
[[nodiscard]] inline InferenceGraph::Value normalize_tokens(InferenceGraph& graph, InferenceGraph::Value tokens,
    const TransformerBlock::Layer& weights, uint32_t axis, float epsilon)
{
    return graph.add(TensorKernels::Normalize { .axis = axis, .epsilon = epsilon }, { tokens }, { weights[0], weights[1] });
}

/**
 * @brief Attention and a feed forward layer with GELU, each after a layer normalisation and added to what it read.
 * @param graph Graph to add to.
 * @param tokens A value of [..., width, tokens].
 * @param block The block's weights.
 * @param axis The axis of the width, the last but one.
 * @param width Channels of a token.
 * @param expanded Channels inside the feed forward layer.
 * @return A value of the same shape.
 */
[[nodiscard]] inline InferenceGraph::Value add_transformer_block(InferenceGraph& graph, InferenceGraph::Value tokens,
    const TransformerBlock& block, uint32_t axis, uint32_t width, uint32_t heads, uint32_t expanded, float epsilon)
{
    using Value = InferenceGraph::Value;
    using TensorKernels::Activation;
    const auto dense = [&](Value from, uint32_t in, uint32_t out, const TransformerBlock::Layer& weights, Activation activation = Activation::None) {
        return graph.add(TensorKernels::Linear { .in = in, .out = out, .activation = activation }, { from }, { weights[0], weights[1] });
    };

    const Value read = normalize_tokens(graph, tokens, block.norm_attention, axis, epsilon);
    const Value query = dense(read, width, width, block.query);
    const Value key = dense(read, width, width, block.key);
    const Value value = dense(read, width, width, block.value);
    const Value scores = graph.add(TensorKernels::Softmax { .axis = axis + 2 },
        { graph.add(TensorKernels::AttentionScores { .heads = heads }, { query, key }) });
    const Value attended = dense(graph.add(TensorKernels::AttentionMix {}, { scores, value }), width, width, block.output);
    const Value mixed = graph.add(TensorKernels::Add {}, { tokens, attended });

    const Value wide = dense(normalize_tokens(graph, mixed, block.norm_feed, axis, epsilon), width, expanded, block.expand, Activation::Gelu);
    return graph.add(TensorKernels::Add {}, { mixed, dense(wide, expanded, width, block.reduce) });
}

} // namespace MayaFlux::Yantra
