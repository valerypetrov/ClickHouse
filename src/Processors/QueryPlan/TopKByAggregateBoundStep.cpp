#include <Processors/QueryPlan/TopKByAggregateBoundStep.h>

#include <IO/Operators.h>
#include <Processors/QueryPlan/QueryPlanFormat.h>
#include <Processors/TopKThresholdTracker.h>
#include <Processors/Transforms/TopKByAggregateBoundTransform.h>
#include <QueryPipeline/QueryPipelineBuilder.h>
#include <Common/JSONBuilder.h>

namespace DB
{

static ITransformingStep::Traits getTraits()
{
    return ITransformingStep::Traits{
        {
            .returns_single_stream = false,
            .preserves_number_of_streams = true,
            .preserves_sorting = true,
        },
        {
            .preserves_number_of_rows = true,
        }};
}

TopKByAggregateBoundStep::TopKByAggregateBoundStep(
    const SharedHeader & input_header_,
    String value_column_name_,
    Names key_column_names_,
    size_t k_,
    TopKThresholdTrackerPtr threshold_tracker_)
    : ITransformingStep(input_header_, input_header_, getTraits())
    , value_column_name(std::move(value_column_name_))
    , key_column_names(std::move(key_column_names_))
    , k(k_)
    , threshold_tracker(std::move(threshold_tracker_))
{
}

void TopKByAggregateBoundStep::transformPipeline(QueryPipelineBuilder & pipeline, const BuildQueryPipelineSettings &)
{
    pipeline.addSimpleTransform(
        [&](const SharedHeader & header)
        { return std::make_shared<TopKByAggregateBoundTransform>(header, value_column_name, key_column_names, k, threshold_tracker); });
}

void TopKByAggregateBoundStep::describeActions(FormatSettings & settings) const
{
    const String & prefix = settings.detail_prefix;
    settings.out << prefix << "Value: " << value_column_name << '\n';
    settings.out << prefix << "Limit: " << k << (threshold_tracker->getDirection() == 1 ? " ascending" : " descending") << '\n';
}

void TopKByAggregateBoundStep::describeActions(JSONBuilder::JSONMap & map) const
{
    map.add("Value", value_column_name);
    map.add("Limit", k);
    map.add("Ascending", threshold_tracker->getDirection() == 1);
}

QueryPlanStepPtr TopKByAggregateBoundStep::clone() const { return std::make_unique<TopKByAggregateBoundStep>(*this); }

}
