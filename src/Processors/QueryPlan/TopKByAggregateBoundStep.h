#pragma once

#include <Processors/QueryPlan/ITransformingStep.h>

namespace DB
{

class ITopKThresholdTracker;
using TopKThresholdTrackerPtr = std::shared_ptr<ITopKThresholdTracker>;

/// Passes the input of an aggregation ranked by `min(x)` through and publishes the bound of its top groups.
class TopKByAggregateBoundStep : public ITransformingStep
{
public:
    TopKByAggregateBoundStep(
        const SharedHeader & input_header_,
        String value_column_name_,
        Names key_column_names_,
        size_t k_,
        TopKThresholdTrackerPtr threshold_tracker_);

    [[nodiscard]] String getName() const override { return "TopKByAggregateBound"; }

    void transformPipeline(QueryPipelineBuilder & pipeline, const BuildQueryPipelineSettings &) override;

    void describeActions(JSONBuilder::JSONMap & map) const override;
    void describeActions(FormatSettings & settings) const override;

    [[nodiscard]] QueryPlanStepPtr clone() const override;

private:
    void updateOutputHeader() override { output_header = input_headers.front(); }

    String value_column_name;
    Names key_column_names;
    size_t k;
    TopKThresholdTrackerPtr threshold_tracker;
};

}
