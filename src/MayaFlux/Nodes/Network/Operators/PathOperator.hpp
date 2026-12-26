#pragma once
#include "GraphicsOperator.hpp"
#include "MayaFlux/Nodes/Graphics/PathGeneratorNode.hpp"

namespace MayaFlux::Nodes::Network {

/**
 * @struct PathControls
 * @brief Controls of a PathOperator, each a number or a mapped node.
 *
 * They apply to every path. color is a glm::vec4 tint. A network source is per
 * element and is not used.
 */
struct PathControls {
    Control tension;
    Control samples_per_segment;
    Control thickness;
    Control color;
};

MF_DESCRIBE(PathControls)

class MAYAFLUX_API PathOperator : public GraphicsOperator {
public:
    using Controls = PathControls;

    explicit PathOperator(
        Kinesis::InterpolationMode mode = Kinesis::InterpolationMode::CATMULL_ROM,
        Eigen::Index samples_per_segment = 32);

    ~PathOperator() override { m_shutdown.store(true, std::memory_order_release); }

    /**
     * @brief Initialize a single path with given control points and properties.
     */
    void initialize(const std::vector<LineVertex>& vertices);

    /**
     * @brief Initialize multiple paths with given control points and properties.
     * @param paths Vector of control point vectors, one per path.
     * @param mode Interpolation mode for all paths.
     */
    void initialize_paths(
        const std::vector<std::vector<LineVertex>>& paths,
        Kinesis::InterpolationMode mode);

    /**
     * @brief Add a new path with given control points and properties.
     * @param control_points Vector of control points for the path.
     * @param mode Interpolation mode for the path.
     * @param default_samples_per_segment Number of samples to generate per segment (between control points).
     * @param max_control_points Maximum number of control points to store in history for this path
     * @param tension Tension parameter for applicable interpolation modes (e.g. Catmull-Rom)
     */
    void add_path(
        const std::vector<LineVertex>& control_vertices,
        Kinesis::InterpolationMode mode, uint32_t default_samples_per_segment = 32, size_t max_control_points = 64, double tension = 0.5);

    /**
     * @brief Add an externally constructed PathGeneratorNode subtype to the operator.
     *
     * Accepts any PathGeneratorNode subclass (e.g. LineSegmentNode) that was
     * constructed and configured by the caller. The node is appended to m_paths
     * and will participate in process(), get_vertex_data(), and extract_vertices()
     * identically to nodes created by add_path().
     *
     * compute_frame() is called once before insertion so the node's vertex buffer
     * is populated on the first frame.
     *
     * @param node Non-null shared_ptr to a PathGeneratorNode or subclass.
     */
    void add_node(std::shared_ptr<GpuSync::PathGeneratorNode> node);

    void process(float dt) override;

    [[nodiscard]] std::span<const uint8_t> get_vertex_data() const override;
    [[nodiscard]] std::span<const uint8_t> get_vertex_data_for_collection(uint32_t idx) const override;
    [[nodiscard]] Kakshya::VertexLayout get_vertex_layout() const override;
    [[nodiscard]] size_t get_vertex_count() const override;
    [[nodiscard]] bool is_vertex_data_dirty() const override;
    void mark_vertex_data_clean() override;

    /**
     * @brief One DirtyVertexRange per path whose PathGeneratorNode needs a GPU
     *        update, so add_control_point() on one path re-uploads only that
     *        path's vertices.
     *
     * Ranges are in add_path() order, matching get_vertex_data() and
     * build_cluster_ids(); group_index is the path index and feeds
     * get_vertex_data_for_collection(). Empty when no path changed.
     */
    [[nodiscard]] std::vector<DirtyVertexRange> dirty_vertex_ranges() const override;

    /**
     * @brief True: add_control_point()/set_control_points()/clear_path() and
     *        every interpolation-parameter change route through a
     *        PathGeneratorNode dirty flag, so per-path ranges are complete.
     */
    [[nodiscard]] bool supports_incremental_upload() const override { return true; }

    /**
     * @brief Extract current vertex data as LineVertex array
     * @return Vector of LineVertex with current positions, colors, thicknesses
     */
    [[nodiscard]] std::vector<LineVertex> extract_vertices() const;

    void set_parameter(std::string_view param, double value) override;
    [[nodiscard]] std::optional<double> query_state(std::string_view query) const override;
    [[nodiscard]] std::string_view get_type_name() const override { return "Path"; }
    [[nodiscard]] size_t get_point_count() const override;

    /**
     * @brief Overrides GraphicsOperator::build_cluster_ids() for real
     *        multi-path scenes.
     * @return get_vertex_count() elements: entry i is the index of the
     *         path (in initialize_paths()/add_path() order) vertex i
     *         belongs to, in the same concatenation order get_vertex_data()
     *         itself produces. All zero when there is at most one path,
     *         matching the base class default exactly.
     *
     * A single PathOperator holding several independent paths is the same
     * "many complete vertex-array packs" shape PhysicsOperator's collections
     * and TopologyOperator's topologies are. Overriding this is what lets a
     * cluster-scoped GpuFieldOperator binding, or the spatial hash's own
     * cluster guard, treat each path as its own population without a
     * dynamic_cast anywhere in the buffer layer.
     */
    [[nodiscard]] std::vector<uint32_t> build_cluster_ids() const override;

    /**
     * @brief Forwards to the first path's own get_primitive_topology().
     * @return nullopt when there is no path yet; otherwise
     *         m_paths[0]->get_primitive_topology() (PathGeneratorNode
     *         defaults to LINE_STRIP). Same first-element choice
     *         get_vertex_layout() already makes for the aggregate.
     */
    [[nodiscard]] std::optional<Portal::Graphics::PrimitiveTopology> declared_topology() const override;

    /**
     * @brief Coalesces adjacent paths sharing a concatenable topology into one
     *        run. Strip and fan paths are always reported separately.
     */
    std::vector<DrawRun> topology_runs() const override;

    /**
     * @brief Access a specific path node directly.
     * @param i Collection index.
     * @return Shared pointer to the PathGeneratorNode, or nullptr if out of range.
     */
    [[nodiscard]] std::shared_ptr<GpuSync::PathGeneratorNode> get_path(size_t i) const
    {
        if (i >= m_paths.size()) {
            return nullptr;
        }
        return m_paths[i];
    }

    /**
     * @brief Set the number of samples per segment for all paths.
     * @param samples Number of samples to generate per segment between control points.
     */
    [[deprecated("use set({ .samples_per_segment = ... })")]] void set_samples_per_segment(Eigen::Index samples);

    /**
     * @brief Set the tension parameter for all paths (if supported by mode).
     * @param tension Tension value (e.g., for cubic Hermite interpolation).
     */
    [[deprecated("use set({ .tension = ... })")]] void set_tension(double tension);

    /**
     * @brief Set the global thickness for all paths.
     * @param thickness Thickness value to apply to all paths.
     */
    [[deprecated("use set({ .thickness = ... })")]] void set_global_thickness(float thickness);

    /**
     * @brief Set the global color tint for all paths.
     * @param color Color tint to apply to all paths (multiplied with individual tints).
     */
    [[deprecated("use set({ .color = ... })")]] void set_global_color(const glm::vec4& color);

    /**
     * @brief Replace every control point, in extract_vertices() order, keeping the paths.
     * @param vertices One vertex per control point across all paths.
     *
     * When the count differs from the current total this falls back to
     * initialize(), which clears every path and makes one from @p vertices.
     */
    void set_vertices(const std::vector<LineVertex>& vertices);

    /**
     * @brief Get the number of paths currently managed by this operator.
     * @return Number of path collections.
     */
    [[nodiscard]] size_t get_path_count() const { return m_paths.size(); }

    const char* get_vertex_type_name() const override { return "PathVertex"; }

protected:
    void* get_data_at(size_t global_index) override;

private:
    PathControls& m_controls;

    void apply_controls();
    void apply_samples_per_segment(Eigen::Index samples);
    void apply_tension(double tension);
    void apply_thickness(float thickness);
    void apply_color(const glm::vec4& color);

    std::vector<std::shared_ptr<GpuSync::PathGeneratorNode>> m_paths;

    mutable std::vector<uint8_t> m_vertex_data_aggregate;

    Kinesis::InterpolationMode m_default_mode;
    Eigen::Index m_default_samples_per_segment;
    float m_default_thickness { 2.0F };

    mutable std::atomic<uint32_t> m_access_token { 0 };
    std::atomic<bool> m_shutdown { false };
};

} // namespace MayaFlux::Nodes::Network
#include "PathOperator.describe.hpp"
