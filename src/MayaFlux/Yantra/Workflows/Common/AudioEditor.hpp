#pragma once

#include "AudioPlayer.hpp"

#include "MayaFlux/Portal/Forma/Plot/DevicePlot.hpp"
#include "MayaFlux/Portal/Forma/Plot/PlotDetail.hpp"

/**
 * @file AudioEditor.hpp
 * @brief An AudioPlayer with the plots to edit by.
 */

namespace MayaFlux::Yantra::Common {

/** @brief The range of the pitch plot, in octaves above 1 Hz. */
inline constexpr double k_pitch_low = 5.55075000;
inline constexpr double k_pitch_high = 11.03232000;

/** @brief Confidence from which a measured pitch is taken as heard. */
inline constexpr float k_pitch_sure = 0.5F;

/**
 * @class AudioEditor
 * @brief The player of a source, with its spectrogram and pitch, and curves drawn over it.
 *
 * A right drag that reaches into the spectrogram also selects the band of bins it spans there,
 * kept in AudioSource::band beside the time selection. A drag on the other plots selects time only.
 *
 * With Shift held, a left drag on the waveform draws the source's level curve and on the pitch
 * plot its pitch curve. Applying them is up to whoever holds the editor.
 *
 * Each of the source's curves has a part of a lane below the pitch, scaled to its
 * own least and greatest value, with its name, its guide switches and "x" to remove it.
 */
class MAYAFLUX_API AudioEditor : public AudioPlayer {
public:
    /** @param plots Whether the waveform, spectrogram and pitch are laid out at all. */
    AudioEditor(Portal::Forma::Surface surface, std::shared_ptr<AudioSource> source, Events events,
        std::array<bool, 3> plots);

    [[nodiscard]] float weight() const override { return 7.0F; }

    /** @return False when there is no spectrogram on screen to focus. */
    bool focus() override;

protected:
    [[nodiscard]] std::vector<LaneSpec> lanes() const override;
    [[nodiscard]] std::string switch_name() const override { return "player"; }

    void build_lanes() override;
    void clear_lanes() override;
    void draw_lanes() override;
    void attached() override;
    void chosen(const std::optional<Portal::Forma::NavigatorSelection>& selection) override;
    void pressed(glm::vec2 at) override;
    [[nodiscard]] AudioPointer pointer_at(glm::vec2 at) const override;
    [[nodiscard]] std::optional<Kinesis::AABB1D> selection_up() const override;
    void dragged(glm::vec2 at) override;
    [[nodiscard]] Ticks ticks_of(AudioLane lane) const override;
    [[nodiscard]] std::string legend_of(AudioLane lane) const override;
    [[nodiscard]] std::vector<std::pair<Kinesis::AABB2D, Kinesis::AABB1D*>> plot_boxes() override;
    void draw_lane_guides() override;

private:
    void stroke(glm::vec2 from, glm::vec2 to);
    void draw_spectrum();
    void draw_heard();
    void draw_curves();
    void build_measured();
    void draw_measured();

    /** A curve's part of the lane, its line and the range it is scaled to. */
    struct Measured {
        std::shared_ptr<AudioCurves> curves;
        Kinesis::AABB2D box {};
        Portal::Forma::Mapped<std::vector<float>> line;
        double low {};
        double high {};
    };

    std::array<bool, 3> m_plots;
    std::vector<Measured> m_measured;
    Portal::Forma::Mapped<std::vector<float>> m_level;
    Portal::Forma::Mapped<std::vector<float>> m_heard;
    Portal::Forma::Mapped<std::vector<float>> m_target;
    std::shared_ptr<Portal::Forma::Plot::SeriesStorage> m_storage;
    Portal::Forma::Plot::DevicePlot m_raster;
    Portal::Forma::Plot::Detail m_detail;
    std::optional<std::pair<AudioLane, glm::vec2>> m_stroking; ///< Lane drawn in and the last point of it
};

} // namespace MayaFlux::Yantra::Common
