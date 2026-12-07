#pragma once

#include "MayaFlux/Transitive/Reflect/Describe.hpp"
#include "MayaFlux/Transitive/Reflect/EnumReflect.hpp"
#include "MayaFlux/Yantra/Transformers/Transformer.hpp"

/**
 * @file ContourTransformer.hpp
 * @brief Gestures of a sound moved to where an arrangement of its grains puts them.
 */

namespace MayaFlux::Yantra::Granular {

/**
 * @enum ContourQuantity
 * @brief The quantity whose gestures a ContourTransformer moves.
 */
enum class ContourQuantity : uint8_t {
    PITCH, ///< The pitch heard, moved by pitch synchronous overlap add
    LEVEL ///< The level, root mean square of each window, moved by a gain
};

/**
 * @struct ContourTransformerConfig
 * @brief Settings of ContourTransformer, stored whole in the operation's facets.
 */
struct ContourTransformerConfig : TransformerConfig {
    /** What is moved. */
    Reflect::EnumByte<ContourQuantity> quantity { ContourQuantity::PITCH };
    /** Channel the quantity is measured on; every channel is transformed. */
    uint32_t channel { 0 };
    /** PITCH: SwiftF0 weights the pitch is heard with. */
    std::string pitch_weights { "data/tensors/swiftf0/weights.pt" };
    /** PITCH: confidence below which a pitch counts as unheard and the sound is left as it is. */
    double confidence_threshold { 0.5 };
    /** LEVEL: window of the level in samples. */
    uint32_t window_size { 1024 };
    /** LEVEL: distance between level windows in samples. */
    uint32_t hop_size { 256 };
    /** LEVEL: greatest gain applied, so near silence is not raised without bound. */
    double most_gain { 8.0 };
};

MF_DESCRIBE(ContourTransformerConfig)

/**
 * @class ContourTransformer
 * @brief Moves a sound's pitch or level gestures to where an arrangement of its grains puts them.
 *
 * The input is a group of grains in the order they are arranged, with the
 * container they lie in, as RegionSelector answers it. The quantity is measured
 * over the container, gathered over the grains in their order and laid end to end
 * (Kinesis::Discrete::gather_intervals), and imposed on the container's samples
 * from its start: the samples stay where they are and the gestures move. Frames
 * past the grains' summed length, and PITCH frames whose gathered pitch is
 * unheard, are left as they are. The answer is the transformed channels.
 *
 * PITCH hears with a PitchAnalyzer and moves with TemporalTransformer's
 * PITCH_SYNCHRONOUS; it needs the weights, a graphics device and a sound
 * container. Grains with no container fail the transformer's validation and are
 * passed through untransformed, with a warning. LEVEL multiplies
 * by the gathered level over the measured one, interpolated between window
 * centres and held to most_gain.
 *
 * @code
 * const auto by_brightness = RegionSelector(brightest_first).apply_operation(RegionGroupIO { pieces, stream });
 * ContourTransformerConfig config;
 * config.quantity = ContourQuantity::PITCH;
 * const auto moved = ContourTransformer(config).apply_operation(by_brightness);
 * @endcode
 */
class ContourTransformer : public Transformer<Kakshya::RegionGroup, std::vector<Kakshya::DataVariant>> {
public:
    using supports = Supports<ContourTransformerConfig>;

    /**
     * @brief Construct from its settings.
     * @throws std::invalid_argument For a LEVEL hop of 0 or above the window, or a most gain that is not positive.
     */
    MAYAFLUX_API explicit ContourTransformer(ContourTransformerConfig config = {});

    [[nodiscard]] ConfigRefs configs() const override
    {
        return stored_configs(supports {});
    }

    [[nodiscard]] TransformationType get_transformation_type() const override
    {
        return TransformationType::GRANULAR;
    }

protected:
    /** @throws std::runtime_error When the container is not a sound, the channel is not in it, or the pitch cannot be heard. */
    MAYAFLUX_API output_type transform_implementation(input_type& input) override;
};

} // namespace MayaFlux::Yantra::Granular

#include "ContourTransformer.describe.hpp"
