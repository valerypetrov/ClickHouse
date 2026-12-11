#include <Processors/Transforms/TopKByAggregateBoundTransform.h>

#include <Columns/ColumnDecimal.h>
#include <Columns/ColumnsNumber.h>
#include <DataTypes/IDataType.h>
#include <Processors/TopKThresholdTracker.h>
#include <Common/PODArray.h>
#include <Common/UnorderedMapWithMemoryTracking.h>
#include <Common/VectorWithMemoryTracking.h>
#include <Common/assert_cast.h>

#include <optional>

namespace DB
{

namespace ErrorCodes
{
extern const int LOGICAL_ERROR;
}

class TopKByAggregateBoundTransform::IBound
{
public:
    virtual ~IBound() = default;
    virtual void observe(const Chunk & chunk) = 0;
};

namespace
{

/// A stream stops observing after a window of rows in which its full bound chased most rows, or no new group came.
constexpr size_t observation_window_rows = 65536;

/// A stream whose bound is not full also stops observing when no new group came in so many updates.
constexpr size_t max_updates_without_new_group = 8192;

/// Candidates below this share of the hashed range are hashed one by one.
constexpr size_t sparse_candidates_ratio = 16;

template <typename Column>
class Bound final : public TopKByAggregateBoundTransform::IBound
{
    using ValueType = typename Column::ValueType;
    /// A decimal orders by its integer representation, as all values of a column have one scale.
    using Value = std::conditional_t<is_decimal<ValueType> || std::is_signed_v<ValueType>, Int64, UInt64>;

    struct Entry
    {
        Value value;
        UInt32 hash;
    };

public:
    Bound(
        const Block & header, const String & value_column_name, const Names & key_column_names, size_t k_, TopKThresholdTrackerPtr tracker_)
        : value_position(header.getPositionByName(value_column_name))
        , k(k_)
        , ascending(tracker_->getDirection() == 1)
        , tracker(std::move(tracker_))
        , scratch(header.getByPosition(value_position).type->createColumn())
    {
        for (const auto & name : key_column_names)
            key_positions.push_back(header.getPositionByName(name));
    }

    void observe(const Chunk & chunk) override
    {
        const size_t rows = chunk.getNumRows();
        if (frozen || rows == 0)
            return;

        const auto & columns = chunk.getColumns();
        auto value_column = columns[value_position]->convertToFullIfWrapped();
        const auto & data = assert_cast<const Column &>(*value_column).getData();

        refreshSharedBound();
        std::optional<Value> limit = currentLimit();

        candidates.clear();
        for (size_t row = 0; row < rows; ++row)
            if (!limit || better(toValue(data[row]), *limit))
                candidates.push_back(static_cast<UInt32>(row));

        const size_t groups_before = heap.size();
        if (!candidates.empty())
            observeCandidates(columns, data, limit);

        if (heap.size() < k)
        {
            rows_without_new_group = heap.size() > groups_before ? 0 : rows_without_new_group + rows;
            frozen = frozen || rows_without_new_group >= observation_window_rows;
        }
        else
        {
            if (!published || better(heap[0].value, *published))
            {
                published = heap[0].value;
                tracker->testAndSet(toField(*published));
            }

            rows_in_window += rows;
            candidates_in_window += candidates.size();
            if (rows_in_window >= observation_window_rows)
            {
                frozen = 2 * candidates_in_window > rows_in_window;
                rows_in_window = 0;
                candidates_in_window = 0;
            }
        }

        if (frozen)
        {
            candidates = {};
            hashes = {};
        }
    }

private:
    [[nodiscard]] bool better(Value lhs, Value rhs) const { return ascending ? lhs < rhs : lhs > rhs; }

    static Value toValue(const ValueType & value)
    {
        if constexpr (is_decimal<ValueType>)
            return value.value;
        else
            return value;
    }

    Field toField(Value value)
    {
        scratch->popBack(scratch->size());
        if constexpr (is_decimal<ValueType>)
            assert_cast<Column &>(*scratch).insertValue(ValueType(static_cast<typename ValueType::NativeType>(value)));
        else
            assert_cast<Column &>(*scratch).insertValue(static_cast<ValueType>(value));
        return (*scratch)[0];
    }

    void refreshSharedBound()
    {
        if (!tracker->isSet())
            return;

        /// The version is read before the value, so a concurrent update can only make `shared_version` stale.
        const UInt64 version = tracker->getVersion();
        if (version == shared_version)
            return;

        scratch->popBack(scratch->size());
        scratch->insert(tracker->getValue());
        shared_bound = toValue(assert_cast<const Column &>(*scratch).getData()[0]);
        shared_version = version;
    }

    /// A row that is not better than the tighter of the local and the published bound changes neither.
    [[nodiscard]] std::optional<Value> currentLimit() const
    {
        if (heap.size() < k)
            return shared_bound;
        if (shared_bound && better(*shared_bound, heap[0].value))
            return shared_bound;
        return heap[0].value;
    }

    void observeCandidates(const Columns & columns, const typename Column::Container & data, std::optional<Value> & limit)
    {
        const size_t begin = candidates.front();
        const size_t end = candidates.back() + 1;
        const bool sparse = candidates.size() * sparse_candidates_ratio < end - begin;

        hashes.resize(sparse ? candidates.size() : end - begin);
        for (size_t i = 0; i < key_positions.size(); ++i)
        {
            const auto & key_column = *columns[key_positions[i]];
            if (sparse)
            {
                for (size_t j = 0; j < candidates.size(); ++j)
                    key_column.computeHashInto(candidates[j], candidates[j] + 1, &hashes[j], /*initial=*/i == 0);
            }
            else
                key_column.computeHashInto(begin, end, hashes.data(), /*initial=*/i == 0);
        }

        /// The adjacent rows of one group are inserted once, with their best value.
        std::optional<Entry> run;
        for (size_t j = 0; j < candidates.size(); ++j)
        {
            const size_t row = candidates[j];
            const Value value = toValue(data[row]);
            if (limit && !better(value, *limit))
                continue;

            const UInt32 hash = sparse ? hashes[j] : hashes[row - begin];
            if (run && run->hash == hash)
            {
                if (better(value, run->value))
                    run->value = value;
                continue;
            }

            if (run)
            {
                insert(run->hash, run->value);
                if (heap.size() == k)
                    limit = currentLimit();
                else if (updates_without_new_group >= max_updates_without_new_group)
                {
                    frozen = true;
                    return;
                }
            }
            run = Entry{value, hash};
        }

        if (run)
            insert(run->hash, run->value);
    }

    /// The heap keeps the worst of its entries at the root.
    void insert(UInt32 hash, Value value)
    {
        if (auto it = positions.find(hash); it != positions.end())
        {
            if (heap.size() < k)
                ++updates_without_new_group;
            const size_t position = it->second;
            if (better(value, heap[position].value))
            {
                heap[position].value = value;
                siftDown(position);
            }
            return;
        }

        if (heap.size() < k)
        {
            updates_without_new_group = 0;
            heap.push_back({value, hash});
            positions[hash] = heap.size() - 1;
            siftUp(heap.size() - 1);
            return;
        }

        if (!better(value, heap[0].value))
            return;

        positions.erase(heap[0].hash);
        heap[0] = {value, hash};
        positions[hash] = 0;
        siftDown(0);
    }

    void swapEntries(size_t lhs, size_t rhs)
    {
        std::swap(heap[lhs], heap[rhs]);
        positions[heap[lhs].hash] = lhs;
        positions[heap[rhs].hash] = rhs;
    }

    void siftUp(size_t position)
    {
        while (position > 0)
        {
            const size_t parent = (position - 1) / 2;
            if (!better(heap[parent].value, heap[position].value))
                break;
            swapEntries(parent, position);
            position = parent;
        }
    }

    void siftDown(size_t position)
    {
        while (true)
        {
            size_t worst = position;
            const size_t left = 2 * position + 1;
            const size_t right = left + 1;
            if (left < heap.size() && better(heap[worst].value, heap[left].value))
                worst = left;
            if (right < heap.size() && better(heap[worst].value, heap[right].value))
                worst = right;
            if (worst == position)
                break;
            swapEntries(position, worst);
            position = worst;
        }
    }

    const size_t value_position;
    std::vector<size_t> key_positions;
    const size_t k;
    const bool ascending;
    const TopKThresholdTrackerPtr tracker;

    /// One value of the column type converts values to and from `Field`.
    MutableColumnPtr scratch;

    VectorWithMemoryTracking<Entry> heap;
    UnorderedMapWithMemoryTracking<UInt32, size_t> positions;

    std::optional<Value> shared_bound;
    UInt64 shared_version = std::numeric_limits<UInt64>::max();
    std::optional<Value> published;

    PaddedPODArray<UInt32> candidates;
    PaddedPODArray<UInt32> hashes;

    size_t rows_in_window = 0;
    size_t candidates_in_window = 0;
    size_t rows_without_new_group = 0;
    size_t updates_without_new_group = 0;
    bool frozen = false;
};

std::unique_ptr<TopKByAggregateBoundTransform::IBound>
createBound(const Block & header, const String & value, const Names & keys, size_t k, const TopKThresholdTrackerPtr & tracker)
{
    switch (header.getByName(value).type->getTypeId())
    {
        case TypeIndex::UInt8: return std::make_unique<Bound<ColumnUInt8>>(header, value, keys, k, tracker);
        case TypeIndex::UInt16: return std::make_unique<Bound<ColumnUInt16>>(header, value, keys, k, tracker);
        case TypeIndex::UInt32: return std::make_unique<Bound<ColumnUInt32>>(header, value, keys, k, tracker);
        case TypeIndex::UInt64: return std::make_unique<Bound<ColumnUInt64>>(header, value, keys, k, tracker);
        case TypeIndex::Int8: return std::make_unique<Bound<ColumnInt8>>(header, value, keys, k, tracker);
        case TypeIndex::Int16: return std::make_unique<Bound<ColumnInt16>>(header, value, keys, k, tracker);
        case TypeIndex::Int32: return std::make_unique<Bound<ColumnInt32>>(header, value, keys, k, tracker);
        case TypeIndex::Int64: return std::make_unique<Bound<ColumnInt64>>(header, value, keys, k, tracker);
        case TypeIndex::Date: return std::make_unique<Bound<ColumnUInt16>>(header, value, keys, k, tracker);
        case TypeIndex::Date32: return std::make_unique<Bound<ColumnInt32>>(header, value, keys, k, tracker);
        case TypeIndex::DateTime: return std::make_unique<Bound<ColumnUInt32>>(header, value, keys, k, tracker);
        case TypeIndex::DateTime64: return std::make_unique<Bound<ColumnDecimal<DateTime64>>>(header, value, keys, k, tracker);
        case TypeIndex::Decimal32: return std::make_unique<Bound<ColumnDecimal<Decimal32>>>(header, value, keys, k, tracker);
        case TypeIndex::Decimal64: return std::make_unique<Bound<ColumnDecimal<Decimal64>>>(header, value, keys, k, tracker);
        default: throw Exception(ErrorCodes::LOGICAL_ERROR, "Unsupported type of the top-K bound by aggregate: {}", value);
    }
}

}

bool TopKByAggregateBoundTransform::isSupportedValueType(const IDataType & type)
{
    switch (type.getTypeId())
    {
        case TypeIndex::UInt8:
        case TypeIndex::UInt16:
        case TypeIndex::UInt32:
        case TypeIndex::UInt64:
        case TypeIndex::Int8:
        case TypeIndex::Int16:
        case TypeIndex::Int32:
        case TypeIndex::Int64:
        case TypeIndex::Date:
        case TypeIndex::Date32:
        case TypeIndex::DateTime:
        case TypeIndex::DateTime64:
        case TypeIndex::Decimal32:
        case TypeIndex::Decimal64: return true;
        default: return false;
    }
}

TopKByAggregateBoundTransform::TopKByAggregateBoundTransform(
    SharedHeader header_,
    const String & value_column_name,
    const Names & key_column_names,
    size_t k,
    TopKThresholdTrackerPtr threshold_tracker)
    : ISimpleTransform(header_, header_, /*skip_empty_chunks=*/false)
    , bound(createBound(*header_, value_column_name, key_column_names, k, threshold_tracker))
{
}

TopKByAggregateBoundTransform::~TopKByAggregateBoundTransform() = default;

void TopKByAggregateBoundTransform::transform(Chunk & chunk)
{
    bound->observe(chunk);
}

}
