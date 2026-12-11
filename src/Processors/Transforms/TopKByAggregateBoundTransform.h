#pragma once

#include <Processors/ISimpleTransform.h>

namespace DB
{

class IDataType;
class ITopKThresholdTracker;
using TopKThresholdTrackerPtr = std::shared_ptr<ITopKThresholdTracker>;

/// Passes rows to `GROUP BY ... ORDER BY min(x) LIMIT k` and publishes the largest `min(x)` of `k` distinct groups it has seen.
class TopKByAggregateBoundTransform final : public ISimpleTransform
{
public:
    TopKByAggregateBoundTransform(
        SharedHeader header_,
        const String & value_column_name,
        const Names & key_column_names,
        size_t k,
        TopKThresholdTrackerPtr threshold_tracker);

    ~TopKByAggregateBoundTransform() override;

    String getName() const override { return "TopKByAggregateBoundTransform"; }

    /// The types of `x` it tracks: integers up to 64 bits, dates and decimals up to 64 bits.
    static bool isSupportedValueType(const IDataType & type);

    class IBound;

protected:
    void transform(Chunk & chunk) override;

private:
    std::unique_ptr<IBound> bound;
};

}
