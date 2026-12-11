#pragma once

#include "MayaFlux/Kakshya/NDData/Tensor.hpp"
#include "MayaFlux/Kinesis/Vision/LabelVocabulary.hpp"
#include "MayaFlux/Yantra/Executors/GpuResourceManager.hpp"
#include "MayaFlux/Yantra/Executors/TensorKernels/Layers.hpp"

/**
 * @file DinoV2Model.hpp
 * @brief The DINOv2 vision transformer run on the GPU, one feature vector per 14 pixel patch of an image.
 */

namespace MayaFlux::Yantra {

class GpuDispatchRecorder;
struct DependencyStage;

/**
 * @class DinoV2Model
 * @brief A DINOv2 backbone and the linear heads trained on it: an image in, a feature per patch and labels out.
 *
 * Built from the tensors of a Hugging Face Dinov2Model checkpoint, such as the
 * 223 tensors of dinov2_vits14.safetensors. A 14 by 14 convolution with stride 14
 * turns an image into a grid of patches, a class token is placed before them,
 * learned positions are added, and the blocks of pre-norm attention and a
 * GELU feed-forward layer let every patch read every other. The width, number of
 * blocks and heads are read from the weights, so the small, base and large
 * checkpoints load alike; the giant one, which uses another feed-forward layer, is refused.
 *
 * The image is planar float32, red plane then green then blue, each normalised with
 * mean 0.485, 0.456, 0.406 and standard deviation 0.229, 0.224, 0.225. Its width and
 * height are multiples of 14. The positions were learned on a 37 by 37 grid and are
 * resampled to the image's grid with the bicubic interpolation and 0.1 offset of the
 * original code, once for each size. Every token depends on the whole image, so a
 * call is one image and nothing is carried to the next. An image has at most
 * max_tokens tokens. It runs on native float and must not run on the audio thread.
 *
 * Token 0 is the class token and the others follow in rows of the patch grid, from
 * the top left. After the final layer norm they are the features every head reads.
 * Heads are attached with attach_head, and a depth head with attach_depth_head, and run in the same submission:
 * - ImageNet1k: a linear layer over the class token joined with the mean of the
 *   patch tokens, 1000 scores.
 * - Ade20k and Voc2012: batch normalisation and a 1 by 1 convolution over every
 *   patch, 150 or 21 scores per patch. The scores of a class are one row, one
 *   value per patch, at the resolution of the patch grid.
 *
 * A segmentation head is either of the repository's two kinds, told apart by its
 * weights. The linear head reads the last block's normalised tokens. The multi-scale head reads
 * the last four blocks, each put through the final layer norm and stacked, four times the width.
 * It scores better and costs four more norms. Its repository evaluation also averaged several image
 * scales and a flip; this runs the image once.
 *
 * The depth head is the repository's linear one. It reads the last block's tokens before the final
 * layer norm, each patch joined with the class token, and scores 256 evenly spaced depths at every
 * patch. The scores are upsampled depth_upsample times and each cell takes the depth they expect, so
 * the map is that much finer than the patch grid, in the unit and range of the training set.
 *
 * A baseline is what the backbone usually sees. learn_baseline takes it from the runs that follow,
 * and every run after those also says how far each patch is from it: 1 minus the cosine similarity
 * of the patch's features to the baseline's at and around the same place. No head is needed.
 */
class MAYAFLUX_API DinoV2Model {
public:
    /** Pixels along one side of a patch. */
    static constexpr uint32_t patch_size = 14;
    /** Side of the grid of patches the positions were learned on. */
    static constexpr uint32_t reference_grid = 37;
    /** Most tokens, the class token and the patches, one image may have. */
    static constexpr uint32_t max_tokens = 2500;
    /** Cells of a depth map along one side of a patch. */
    static constexpr uint32_t depth_upsample = 4;
    /** Most patches along each axis a baseline comparison may look away from a patch. */
    static constexpr uint32_t max_baseline_reach = 4;

    /**
     * @brief Check that a tensor set holds the backbone weights.
     * @param weights Candidate weights.
     * @return Empty when usable, otherwise the first missing tensor or shape mismatch.
     */
    [[nodiscard]] static std::string diagnose(const Kakshya::TensorSet& weights);

    /**
     * @brief Check that a tensor set holds the weights of a head for a backbone of this width.
     * @param vocabulary The head's labels.
     * @param width Width of the backbone's features, as width() gives it.
     * @param weights Candidate weights: the ImageNet linear head as tensors weight and bias, or a segmentation
     *        checkpoint's decode_head tensors, linear or multi-scale, which may sit under any prefix.
     * @return Empty when usable, otherwise the first missing tensor or shape mismatch.
     */
    [[nodiscard]] static std::string diagnose_head(Kinesis::Vision::LabelVocabulary vocabulary, uint32_t width, const Kakshya::TensorSet& weights);

    /**
     * @brief Check that a tensor set holds the weights of a depth head for a backbone of this width.
     * @param width Width of the backbone's features, as width() gives it.
     * @param weights Candidate weights: a depth checkpoint's decode_head.conv_depth tensors, which may sit under any prefix.
     * @return Empty when usable, otherwise the first missing tensor or shape mismatch.
     */
    [[nodiscard]] static std::string diagnose_depth_head(uint32_t width, const Kakshya::TensorSet& weights);

    /**
     * @brief Patches along one axis for an image of this many pixels, 0 when it is not a multiple of patch_size.
     */
    [[nodiscard]] static uint32_t grid_extent(uint32_t pixels) noexcept;

    /**
     * @brief Upload the weights and prepare the GPU resources.
     * @param weights A set that diagnose accepts. Other element types than float32 are converted.
     * @throws std::invalid_argument When diagnose rejects the set, raised before any device is touched, or a tensor cannot become float32.
     * @throws std::runtime_error When no device is available.
     */
    explicit DinoV2Model(const Kakshya::TensorSet& weights);

    /**
     * @brief As above, appending to a recording the caller shares with other work.
     * @param weights A set that diagnose accepts.
     * @param recording Recording the model records into and whose compute isolation it follows. Null gives the model its own.
     */
    DinoV2Model(const Kakshya::TensorSet& weights, std::shared_ptr<GpuDispatchRecorder> recording);
    ~DinoV2Model();

    DinoV2Model(const DinoV2Model&) = delete;
    DinoV2Model& operator=(const DinoV2Model&) = delete;
    DinoV2Model(DinoV2Model&&) = delete;
    DinoV2Model& operator=(DinoV2Model&&) = delete;

    /**
     * @brief The recording the model records into.
     *
     * Its weights are uploaded through it, so a model that reads them records here too.
     */
    [[nodiscard]] std::shared_ptr<GpuDispatchRecorder> recording() const noexcept;

    /** @brief Width of the features, 384 for the small checkpoint. */
    [[nodiscard]] uint32_t width() const noexcept;

    /**
     * @brief Add a head, replacing one attached before for the same vocabulary.
     * @param vocabulary The head's labels.
     * @param weights A set that diagnose_head accepts for width().
     * @throws std::invalid_argument When diagnose_head rejects the set.
     * @throws std::logic_error While a submission has not been collected.
     */
    void attach_head(Kinesis::Vision::LabelVocabulary vocabulary, const Kakshya::TensorSet& weights);

    /** @brief Whether a head is attached. */
    [[nodiscard]] bool has_head(Kinesis::Vision::LabelVocabulary vocabulary) const noexcept;

    /**
     * @brief Add the depth head, replacing one attached before.
     * @param weights A set that diagnose_depth_head accepts for width().
     * @param min_depth Depth the first bin stands for, as the head was trained: 0.001 for both published sets.
     * @param max_depth Depth the last bin stands for: 10 for the head trained on NYU, 80 for the one trained on KITTI.
     * @throws std::invalid_argument When diagnose_depth_head rejects the set, or the range is empty or not finite.
     * @throws std::logic_error While a submission has not been collected.
     */
    void attach_depth_head(const Kakshya::TensorSet& weights, float min_depth, float max_depth);

    /** @brief Whether a depth head is attached. */
    [[nodiscard]] bool has_depth_head() const noexcept;

    /**
     * @brief Take a baseline from the runs that follow, replacing any taken before.
     *
     * The next warmup runs are passed over, as a camera's first frames are often dim or still
     * settling, and the frames runs after them are averaged. Every later run gives its departures.
     * An image of another patch grid starts the averaging over from that image.
     *
     * @param frames Runs the baseline averages, at least 1.
     * @param warmup Runs passed over first.
     * @param reach Patches along each axis a patch looks for its match, 0 to its own place only.
     * @throws std::invalid_argument When frames is 0 or reach is above max_baseline_reach.
     * @throws std::logic_error While a submission has not been collected.
     */
    void learn_baseline(uint32_t frames, uint32_t warmup = 0, uint32_t reach = 1);

    /**
     * @brief Drop the baseline, so that later runs neither learn nor compare.
     * @throws std::logic_error While a submission has not been collected.
     */
    void forget_baseline();

    /** @brief Whether a baseline was asked for and not forgotten, learned or still being learned. */
    [[nodiscard]] bool learns_baseline() const noexcept;

    /** @brief Whether the baseline has all its runs, so that the next run compares. */
    [[nodiscard]] bool has_baseline() const noexcept;

    /**
     * @brief Run one image.
     * @param pixels Planar normalised float32, 3 * width * height values.
     * @param width Pixels across, a multiple of patch_size.
     * @param height Pixels down, a multiple of patch_size.
     * @return The final features of every token in turn, token after token, tokens(width, height) * width() values.
     * @throws std::invalid_argument When the size is not a multiple of patch_size, has more than max_tokens tokens, or pixels holds another count.
     */
    [[nodiscard]] std::vector<float> process(std::span<const float> pixels, uint32_t width, uint32_t height);

    /**
     * @brief Run one image and submit, without waiting.
     *
     * Poll ready, then collect. One submission is outstanding at a time. With a
     * shared recording everything recorded on it so far goes in the same submission.
     *
     * @return False when an earlier submission has not been collected; nothing is then run.
     * @throws std::invalid_argument As process.
     */
    [[nodiscard]] bool submit(std::span<const float> pixels, uint32_t width, uint32_t height);

    /** @brief True when nothing is outstanding or the submission has completed. Never waits. */
    [[nodiscard]] bool ready() const;

    /**
     * @brief The features of the outstanding image, once it has completed.
     * @return As process returns them. Nothing when nothing is outstanding or it has not completed. Never waits.
     */
    [[nodiscard]] std::optional<std::vector<float>> collect();

    /**
     * @brief As submit, for an image already on the device.
     * @param pixels Device address of 3 * width * height float32 values, planar and normalised as process
     *        expects, readable by the recording's queue when its next submission runs.
     * @throws std::invalid_argument When the size is not a multiple of patch_size or has more than max_tokens tokens.
     */
    [[nodiscard]] bool submit_resident(uint64_t pixels, uint32_t width, uint32_t height);

    /**
     * @brief Give the latest image's features, head scores, depth map and departures to another recording.
     *
     * For a compute shader that reads them on another recording, after the run has been
     * collected. See GpuResourceManager::hand_over_shared.
     *
     * @param next The recording that reads them.
     * @throws std::logic_error While a submission has not been collected.
     */
    void hand_over_results(GpuDispatchRecorder& next);

    /**
     * @brief Run the image already in the input buffer and submit, without waiting.
     *
     * As submit, for an image a caller has already written there.
     *
     * @return False when an earlier submission has not been collected; nothing is then run.
     * @throws std::invalid_argument When the size is not a multiple of patch_size or has more than max_tokens tokens.
     */
    [[nodiscard]] bool submit_image(uint32_t width, uint32_t height);

    /**
     * @brief Take the outstanding image once it has completed, leaving its features on the device.
     *
     * Where collect reads the features back, this only ends the submission, for a consumer that reads the
     * device buffers or the heads.
     *
     * @return The number of tokens. Nothing when nothing is outstanding or it has not completed. Never waits.
     */
    [[nodiscard]] std::optional<uint32_t> finish();

    /**
     * @brief The device buffer a caller fills with an image before record, 3 * width * height float32 values.
     *
     * It follows the model when the size grows and is overwritten by the next image.
     * A consumer on the same recording imports it with import_shared.
     */
    [[nodiscard]] SharedSlot input_buffer(uint32_t width, uint32_t height);

    /**
     * @brief Record the network on the image already in the input buffer, without a submission.
     * @return The number of tokens recorded.
     * @throws std::invalid_argument As process for the size.
     */
    [[nodiscard]] size_t record(uint32_t width, uint32_t height);

    /** @brief Tokens an image of this size has: the class token and one for each patch, 0 when the size is not accepted. */
    [[nodiscard]] static uint32_t tokens(uint32_t width, uint32_t height) noexcept;

    /**
     * @brief The device buffer of the final features, width() rows of one float32 per token.
     *
     * It exists from this call on, follows the model when it grows and is overwritten by the next image.
     */
    [[nodiscard]] SharedSlot token_buffer();

    /**
     * @brief The frame's own vector for the latest image: the class token, then the mean of the patch tokens, 2 * width() values.
     * @throws std::logic_error When nothing has been run.
     */
    [[nodiscard]] std::vector<float> embedding();

    /**
     * @brief A handle to the device buffer of the final features, for a result that carries it.
     *
     * The buffer is token_buffer's: width() rows of one float32 per token, valid until the next image.
     */
    [[nodiscard]] std::shared_ptr<Portal::Graphics::GpuBufferHandle> token_handle();

    /**
     * @brief The scores of the ImageNet1k head for the latest image, 1000 values.
     * @throws std::logic_error When the head is not attached or nothing has been run.
     */
    [[nodiscard]] std::vector<float> class_scores();

    /**
     * @brief The scores of a segmentation head for the latest image, one row for each class, one value for each patch.
     * @param vocabulary Ade20k or Voc2012.
     * @return label_count(vocabulary) rows of grid_width * grid_height values, the patches in rows from the top left.
     * @throws std::logic_error When the head is not attached or nothing has been run.
     * @throws std::invalid_argument When the vocabulary is ImageNet1k.
     */
    [[nodiscard]] std::vector<float> patch_scores(Kinesis::Vision::LabelVocabulary vocabulary);

    /**
     * @brief The device buffer of a head's scores for the latest image.
     *
     * The ImageNet1k head has 1000 float32 values. A segmentation head has
     * label_count rows of one value per token, token 0 being the class token's, so a
     * patch's value is at its index plus 1.
     */
    [[nodiscard]] SharedSlot score_buffer(Kinesis::Vision::LabelVocabulary vocabulary);

    /**
     * @brief The depth map of the latest image, in rows from the top left.
     *
     * grid_width() * depth_upsample cells across by grid_height() * depth_upsample down. A cell covers the
     * same share of the image wherever the image is resized to.
     *
     * @throws std::logic_error When no image has been run with a depth head attached.
     */
    [[nodiscard]] std::vector<float> depth();

    /**
     * @brief The device buffer of the depth map, float32, laid out as depth() gives it.
     *
     * It exists from this call on, follows the model when it grows and is overwritten by the next image.
     */
    [[nodiscard]] SharedSlot depth_buffer();

    /**
     * @brief How far each patch of the latest image is from the baseline, in rows from the top left.
     *
     * 0 where a patch looks as the baseline did there, 1 where it is unrelated, at most 2.
     *
     * @return grid_width() * grid_height() values, empty when the latest run compared nothing.
     */
    [[nodiscard]] std::vector<float> departures();

    /**
     * @brief The device buffer of the departures, float32, laid out as departures() gives them.
     *
     * It exists from this call on, follows the model when it grows and is overwritten by the next image.
     */
    [[nodiscard]] SharedSlot departure_buffer();

    /**
     * @brief Device buffers append_blocks works in, for a model that runs the blocks inside its own graph.
     *
     * Heads are 64 wide and the feed forward layer is 4 times the width.
     */
    using TrunkBuffers = TensorKernels::TransformerBuffers;

    /** @brief Number of transformer blocks, 12 for the small checkpoint. */
    [[nodiscard]] uint32_t blocks() const noexcept;

    /** @brief Attention heads of every block. */
    [[nodiscard]] uint32_t heads() const noexcept;

    /**
     * @brief The position of every token of an image, width() rows of one value per token.
     * @param width Pixels across, a multiple of patch_size.
     * @param height Pixels down, a multiple of patch_size.
     * @param offset Added to the grid's extent when the learned grid is resampled to it: 0.1 is the original
     *        repository's rule and 0 the one of Hugging Face transformers. A model trained on this backbone
     *        needs the rule it was trained with.
     * @throws std::invalid_argument When the size is not accepted.
     */
    [[nodiscard]] std::vector<float> positions(uint32_t width, uint32_t height, double offset) const;

    /**
     * @brief Append the stages that turn an image into tokens: the patch embedding, the class token and the positions.
     *
     * The stages use the model's weights and the caller's buffers, so they can be
     * recorded by any context of the same device. Nothing of the model's own state
     * changes.
     *
     * @param stages Stages to append to.
     * @param width Pixels across, a multiple of patch_size.
     * @param height Pixels down, a multiple of patch_size.
     * @param image Device address of the planar normalised image.
     * @param positions Device address of what positions() gives for this size.
     * @param patches Scratch of width() values per patch.
     * @param hidden The tokens written, width() rows of one value per token.
     * @return The number of tokens.
     * @throws std::invalid_argument When the size is not accepted.
     */
    uint32_t append_embedding(std::vector<DependencyStage>& stages, uint32_t width, uint32_t height,
        uint64_t image, uint64_t positions, uint64_t patches, uint64_t hidden) const;

    /**
     * @brief Append blocks first to first + count - 1 over the tokens in buffers.hidden.
     * @throws std::invalid_argument When the range leaves the model's blocks or tokens is 0.
     */
    void append_blocks(std::vector<DependencyStage>& stages, uint32_t first, uint32_t count,
        const TrunkBuffers& buffers, uint32_t tokens) const;

    /** @brief Patches across the latest image. */
    [[nodiscard]] uint32_t grid_width() const noexcept;

    /** @brief Patches down the latest image. */
    [[nodiscard]] uint32_t grid_height() const noexcept;

private:
    struct Impl;
    std::unique_ptr<Impl> m_impl;
};

} // namespace MayaFlux::Yantra
