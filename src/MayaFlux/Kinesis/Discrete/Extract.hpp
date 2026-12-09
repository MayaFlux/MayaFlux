#pragma once

/**
 * @file Extract.hpp
 * @brief Discrete sequence extraction primitives for MayaFlux::Kinesis
 *
 * Pure numerical functions operating on contiguous double-precision spans.
 * No MayaFlux type dependencies. Domain-agnostic — the same primitives
 * serve audio, visual, control, and any other sampled sequence.
 *
 * Analysis answers "which windows qualify?" Extract answers "give me the data."
 * Callers loop over channels; no multichannel wrappers are provided.
 */

namespace MayaFlux::Kinesis::Discrete {

// ============================================================================
// Window parameter validation
// ============================================================================

/**
 * @brief Validate window/hop parameters for windowed processing
 * @param window_size Samples per window
 * @param hop_size Samples between window starts
 * @param data_size Number of input samples (0 = accept unconditionally)
 * @return true if parameters permit at least one processing pass
 */
[[nodiscard]] MAYAFLUX_API bool validate_window_parameters(
    uint32_t window_size,
    uint32_t hop_size,
    size_t data_size) noexcept;

// ============================================================================
// Interval utilities
// ============================================================================

/**
 * @brief Merge overlapping or adjacent half-open intervals
 * @param intervals Unsorted [start, end) pairs
 * @return Sorted, non-overlapping merged intervals
 */
[[nodiscard]] MAYAFLUX_API std::vector<std::pair<size_t, size_t>> merge_intervals(
    const std::vector<std::pair<size_t, size_t>>& intervals);

/**
 * @brief Parts covered by both of two sets of half-open intervals
 * @param first Unsorted [start, end) pairs
 * @param second Unsorted [start, end) pairs
 * @return Sorted, non-overlapping [start, end) pairs, each inside both sets
 */
[[nodiscard]] MAYAFLUX_API std::vector<std::pair<size_t, size_t>> intersect_intervals(
    const std::vector<std::pair<size_t, size_t>>& first,
    const std::vector<std::pair<size_t, size_t>>& second);

/**
 * @brief Copy data from a set of half-open intervals into a flat vector
 * @param data Source span
 * @param intervals [start, end) pairs, copied in the order given, each whole, overlapping or not
 * @return Concatenated data from all intervals; those reaching past the data are skipped
 */
[[nodiscard]] MAYAFLUX_API std::vector<double> slice_intervals(
    std::span<const double> data,
    const std::vector<std::pair<size_t, size_t>>& intervals);

/**
 * @brief Pieces of data laid at given starts and summed where they overlap, each shaped over its own length
 *
 * The counterpart of slice_intervals: piece i is data over intervals[i], multiplied by the shape and added
 * into the result from starts[i]. The shape's weights are spread evenly over each piece, its first on the
 * piece's first sample and its last on the piece's last, read linearly between, so pieces of any length
 * take the same shape. A piece of one sample takes the first weight.
 *
 * @param data      Source span
 * @param intervals [start, end) pairs of data, in any order; any may repeat or overlap. One that is empty,
 *                  reversed or reaches past the data is skipped, and so is one with no start.
 * @param starts    Where each piece begins in the result, one per interval
 * @param shape     Weights over each piece; empty leaves pieces as they are, one weight scales them
 * @return As long as the furthest piece reaches; empty when no piece is laid
 */
[[nodiscard]] MAYAFLUX_API std::vector<double> overlap_add_intervals(
    std::span<const double> data,
    const std::vector<std::pair<size_t, size_t>>& intervals,
    std::span<const size_t> starts,
    std::span<const double> shape = {});

/**
 * @brief Share of the values inside each interval that are at or above a threshold
 * @param values One value per position
 * @param positions Sample position of each value, ascending
 * @param intervals [start, end) pairs; a value belongs to an interval holding its position
 * @param threshold Value at or above which a value counts
 * @return One share in [0, 1] per interval, 0 for an interval holding no values
 */
[[nodiscard]] MAYAFLUX_API std::vector<double> interval_share_above(
    std::span<const double> values,
    std::span<const size_t> positions,
    const std::vector<std::pair<size_t, size_t>>& intervals,
    double threshold);

/**
 * @brief Median of the values inside each interval
 * @param values One value per position
 * @param positions Sample position of each value, ascending
 * @param intervals [start, end) pairs; a value belongs to an interval holding its position
 * @return One median per interval, the mean of the two middle values for an even count, 0 for an interval holding no values
 */
[[nodiscard]] MAYAFLUX_API std::vector<double> interval_median(
    std::span<const double> values,
    std::span<const size_t> positions,
    const std::vector<std::pair<size_t, size_t>>& intervals);

/**
 * @brief Mean of an evenly spaced series over each interval, each value weighted by its overlap
 *
 * Value i covers [i * value_span, (i + 1) * value_span). Unlike interval_median,
 * which takes the values that start inside an interval, an interval shorter than
 * value_span still reads the values it lies on. Positions past the last value
 * do not count.
 *
 * @param values One value per stretch of value_span positions
 * @param value_span Positions each value covers
 * @param intervals [start, end) pairs
 * @return One mean per interval, 0 for an interval that overlaps no value
 */
[[nodiscard]] MAYAFLUX_API std::vector<double> interval_weighted_mean(
    std::span<const double> values,
    size_t value_span,
    const std::vector<std::pair<size_t, size_t>>& intervals);

/**
 * @brief The values of a positioned series over intervals, in the intervals' order, laid end to end
 *
 * Value i stands at positions[i]. Each interval takes the values whose position lies in it, in their
 * order, and moves them so that the interval starts where the one before it ended. Every interval keeps
 * its length, so the gathered series spans their summed length. Intervals may come in any order, repeat
 * or overlap; an empty or reversed one takes nothing and adds no length.
 *
 * @param values One value per position; only as many as there are positions are read
 * @param positions Where each value stands, ascending
 * @param intervals [start, end) pairs, in the order wanted
 * @return The gathered positions, ascending from 0, and their values
 */
[[nodiscard]] MAYAFLUX_API std::pair<std::vector<size_t>, std::vector<double>> gather_intervals(
    std::span<const double> values,
    std::span<const size_t> positions,
    const std::vector<std::pair<size_t, size_t>>& intervals);

/**
 * @brief Consecutive [start, end) intervals covering [0, length), cut at each position
 * @param positions Cut points, in any order; those at 0, at or past length, or repeated are ignored
 * @param length Total span length
 * @return [0, p1), [p1, p2), ..., [pk, length); empty for a length of 0
 */
[[nodiscard]] MAYAFLUX_API std::vector<std::pair<size_t, size_t>> spans_between(
    std::span<const size_t> positions,
    size_t length);

/**
 * @brief Intervals of a signal made by joining spans of another, as intervals of that other
 *
 * Position 0 of the joined signal is spans[0].first, and each span follows the one
 * before with no gap. An interval crossing a join is split there.
 *
 * @param intervals [start, end) pairs in the joined signal
 * @param spans [start, end) pairs of the source, in the order joined
 * @return The source's [start, end) pairs, in the order of the intervals, past the joined length dropped
 */
[[nodiscard]] MAYAFLUX_API std::vector<std::pair<size_t, size_t>> unjoin_intervals(
    const std::vector<std::pair<size_t, size_t>>& intervals,
    const std::vector<std::pair<size_t, size_t>>& spans);

/**
 * @brief Build [start, end) intervals centred on a set of positions
 * @param positions Sample indices of region centres
 * @param half_region Radius in samples on each side
 * @param data_size Total span length for clamping
 * @return One [start, end) pair per position
 */
[[nodiscard]] MAYAFLUX_API std::vector<std::pair<size_t, size_t>> regions_around_positions(
    const std::vector<size_t>& positions,
    size_t half_region,
    size_t data_size);

/**
 * @brief Build [start, end) intervals from window start indices
 * @param window_starts Starting sample indices of qualifying windows
 * @param window_size Samples per window
 * @param data_size Total span length for clamping
 * @return One [start, end) pair per window start
 */
[[nodiscard]] MAYAFLUX_API std::vector<std::pair<size_t, size_t>> intervals_from_window_starts(
    const std::vector<size_t>& window_starts,
    uint32_t window_size,
    size_t data_size);

// ============================================================================
// Windowing
// ============================================================================

/**
 * @brief Extract overlapping windows as a flat concatenated vector
 * @param data Source span
 * @param window_size Samples per window
 * @param overlap Overlap ratio in [0, 1)
 * @return Concatenated window data; empty if window_size == 0 or overlap >= 1
 */
[[nodiscard]] MAYAFLUX_API std::vector<double> overlapping_windows(
    std::span<const double> data,
    uint32_t window_size,
    double overlap);

/**
 * @brief Extract windows at specific starting indices as a flat concatenated vector
 * @param data Source span
 * @param window_starts Starting sample indices
 * @param window_size Samples per window
 * @return Concatenated window data
 */
[[nodiscard]] MAYAFLUX_API std::vector<double> windowed_by_indices(
    std::span<const double> data,
    const std::vector<size_t>& window_starts,
    uint32_t window_size);

} // namespace MayaFlux::Kinesis::Discrete
