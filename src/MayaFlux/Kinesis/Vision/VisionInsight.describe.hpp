#pragma once

#include "MayaFlux/Transitive/Reflect/Describe.hpp"

#ifndef MAYAFLUX_REFLECT_SCAN

namespace MayaFlux::Reflect::Generated {

template <>
struct Description<::MayaFlux::Kinesis::Vision::DetectFeaturesAnalysis> {
    static constexpr std::string_view name = "MayaFlux::Kinesis::Vision::DetectFeaturesAnalysis";

    static constexpr auto members()
    {
        return std::tuple {
            Member<&::MayaFlux::Kinesis::Vision::DetectFeaturesAnalysis::centroid> { "centroid" },
            Member<&::MayaFlux::Kinesis::Vision::DetectFeaturesAnalysis::bounds> { "bounds" },
            Member<&::MayaFlux::Kinesis::Vision::DetectFeaturesAnalysis::mean_response> { "mean_response" },
        };
    }
};

template <>
struct Description<::MayaFlux::Kinesis::Vision::FieldSample> {
    static constexpr std::string_view name = "MayaFlux::Kinesis::Vision::FieldSample";

    static constexpr auto members()
    {
        return std::tuple {
            Member<&::MayaFlux::Kinesis::Vision::FieldSample::mean> { "mean" },
            Member<&::MayaFlux::Kinesis::Vision::FieldSample::min_val> { "min_val" },
            Member<&::MayaFlux::Kinesis::Vision::FieldSample::max_val> { "max_val" },
        };
    }
};

template <>
struct Description<::MayaFlux::Kinesis::Vision::MeasureAppearanceAnalysis> {
    static constexpr std::string_view name = "MayaFlux::Kinesis::Vision::MeasureAppearanceAnalysis";

    static constexpr auto members()
    {
        return std::tuple {
            Member<&::MayaFlux::Kinesis::Vision::MeasureAppearanceAnalysis::gradient> { "gradient" },
            Member<&::MayaFlux::Kinesis::Vision::MeasureAppearanceAnalysis::histogram> { "histogram" },
            Member<&::MayaFlux::Kinesis::Vision::MeasureAppearanceAnalysis::mean_brightness> { "mean_brightness" },
        };
    }
};

template <>
struct Description<::MayaFlux::Kinesis::Vision::TrackObjectsAnalysis> {
    static constexpr std::string_view name = "MayaFlux::Kinesis::Vision::TrackObjectsAnalysis";

    static constexpr auto members()
    {
        return std::tuple {
            Member<&::MayaFlux::Kinesis::Vision::TrackObjectsAnalysis::centroid> { "centroid" },
            Member<&::MayaFlux::Kinesis::Vision::TrackObjectsAnalysis::velocity> { "velocity" },
            Member<&::MayaFlux::Kinesis::Vision::TrackObjectsAnalysis::bounds> { "bounds" },
            Member<&::MayaFlux::Kinesis::Vision::TrackObjectsAnalysis::mean_speed_px> { "mean_speed_px" },
            Member<&::MayaFlux::Kinesis::Vision::TrackObjectsAnalysis::mean_age> { "mean_age" },
            Member<&::MayaFlux::Kinesis::Vision::TrackObjectsAnalysis::max_age> { "max_age" },
            Member<&::MayaFlux::Kinesis::Vision::TrackObjectsAnalysis::tracked_count> { "tracked_count" },
            Member<&::MayaFlux::Kinesis::Vision::TrackObjectsAnalysis::lost_count> { "lost_count" },
        };
    }
};

template <>
struct Description<::MayaFlux::Kinesis::Vision::VisionAnalysis> {
    static constexpr std::string_view name = "MayaFlux::Kinesis::Vision::VisionAnalysis";

    static constexpr auto members()
    {
        return std::tuple {
            Member<&::MayaFlux::Kinesis::Vision::VisionAnalysis::assembly> { "assembly" },
            Member<&::MayaFlux::Kinesis::Vision::VisionAnalysis::track_objects> { "track_objects" },
            Member<&::MayaFlux::Kinesis::Vision::VisionAnalysis::detect_features> { "detect_features" },
            Member<&::MayaFlux::Kinesis::Vision::VisionAnalysis::measure_appearance> { "measure_appearance" },
            Member<&::MayaFlux::Kinesis::Vision::VisionAnalysis::classify> { "classify" },
            Member<&::MayaFlux::Kinesis::Vision::VisionAnalysis::embed> { "embed" },
            Member<&::MayaFlux::Kinesis::Vision::VisionAnalysis::pose> { "pose" },
            Member<&::MayaFlux::Kinesis::Vision::VisionAnalysis::detect_edges> { "detect_edges" },
            Member<&::MayaFlux::Kinesis::Vision::VisionAnalysis::estimate_motion> { "estimate_motion" },
            Member<&::MayaFlux::Kinesis::Vision::VisionAnalysis::class_map> { "class_map" },
            Member<&::MayaFlux::Kinesis::Vision::VisionAnalysis::depth> { "depth" },
            Member<&::MayaFlux::Kinesis::Vision::VisionAnalysis::anomaly> { "anomaly" },
            Member<&::MayaFlux::Kinesis::Vision::VisionAnalysis::anomaly_peak> { "anomaly_peak" },
            Member<&::MayaFlux::Kinesis::Vision::VisionAnalysis::class_scores> { "class_scores" },
            Member<&::MayaFlux::Kinesis::Vision::VisionAnalysis::label_map> { "label_map" },
            Member<&::MayaFlux::Kinesis::Vision::VisionAnalysis::track_export> { "track_export" },
            Member<&::MayaFlux::Kinesis::Vision::VisionAnalysis::keypoint_export> { "keypoint_export" },
            Member<&::MayaFlux::Kinesis::Vision::VisionAnalysis::track_features> { "track_features" },
            Member<&::MayaFlux::Kinesis::Vision::VisionAnalysis::motion_activity> { "motion_activity" },
            Member<&::MayaFlux::Kinesis::Vision::VisionAnalysis::layer> { "layer" },
        };
    }
};

}

#endif
