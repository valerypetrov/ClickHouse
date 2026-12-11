#include <AggregateFunctions/IAggregateFunction.h>
#include <Columns/ColumnConst.h>
#include <DataTypes/TypeTree.h>
#include <Functions/FunctionTopKFilter.h>
#include <Functions/FunctionsLogical.h>
#include <Functions/IFunctionAdaptors.h>
#include <Interpreters/ActionsDAG.h>
#include <Processors/QueryPlan/AggregatingStep.h>
#include <Processors/QueryPlan/ExpressionStep.h>
#include <Processors/QueryPlan/FilterStep.h>
#include <Processors/QueryPlan/LimitStep.h>
#include <Processors/QueryPlan/Optimizations/Optimizations.h>
#include <Processors/QueryPlan/ReadFromMergeTree.h>
#include <Processors/QueryPlan/SortingStep.h>
#include <Processors/QueryPlan/TopKByAggregateBoundStep.h>
#include <Processors/TopKThresholdTracker.h>
#include <Processors/Transforms/TopKByAggregateBoundTransform.h>
#include <Storages/StorageInMemoryMetadata.h>
#include <Common/MapWithMemoryTracking.h>
#include <Common/SipHash.h>
#include <Common/VectorWithMemoryTracking.h>
#include <Common/logger_useful.h>

namespace DB::QueryPlanOptimizations
{

namespace
{

/// The bound keeps the best value of `LIMIT` plus `OFFSET` groups per stream.
constexpr size_t max_limit = 100000;

/// The input column that the output `name` of `dag` forwards through aliases; null if it is computed.
const String * findForwardedInput(const ActionsDAG & dag, const String & name)
{
    const auto * node = dag.tryFindInOutputs(name);
    if (!node)
        return nullptr;
    while (node->type == ActionsDAG::ActionType::ALIAS)
        node = node->children.front();
    if (node->type != ActionsDAG::ActionType::INPUT)
        return nullptr;
    return &node->result_name;
}

/// The bound counts groups by hash, so it takes only keys whose equal values always hash equally, which excludes floats.
bool isSupportedKeyType(const IDataType & type)
{
    return !anyInTypeTree(
        type,
        [](const IDataType & node)
        {
            WhichDataType which(node);
            return !(
                which.isInteger() || which.isDecimal() || which.isDateOrDate32OrDateTimeOrDateTime64() || which.isStringOrFixedString()
                || which.isEnum() || which.isUUID() || which.isIPv4() || which.isIPv6() || which.isNullable() || which.isLowCardinality()
                || which.isTuple() || which.isArray());
        });
}

bool hasNodeNamed(const ActionsDAG & dag, const String & name, const ActionsDAG::Node * except = nullptr)
{
    for (const auto & node : dag.getNodes())
        if (&node != except && node.result_name == name)
            return true;
    return false;
}

/// Copies the computation of the aggregated value through the steps of `path` into the PREWHERE, if no function of it can throw.
class ValueCopier
{
public:
    ValueCopier(
        const VectorWithMemoryTracking<const ActionsDAG *> & path_,
        ActionsDAG & target_,
        const ReadFromMergeTree & read_step_,
        NameSet & read_inputs_)
        : path(path_)
        , target(target_)
        , read_step(read_step_)
        , read_inputs(read_inputs_)
    {
    }

    /// The node of `target` computing the column `name` of the input of the aggregation, or null.
    const ActionsDAG::Node * copyColumn(const String & name) { return resolve(0, name); }

    /// The reader finds the columns of the PREWHERE by name, so a new node must not take a name in use.
    [[nodiscard]] bool isNewName(const String & name) const { return !hasNodeNamed(target, name) && isNewNameForRead(name); }

    [[nodiscard]] bool isNewNameForRead(const String & name) const
    {
        const auto & read_columns = read_step.getAllColumnNames();
        return !read_step.getOutputHeader()->has(name) && std::ranges::find(read_columns, name) == read_columns.end();
    }

private:
    const ActionsDAG::Node * resolve(size_t level, const String & name)
    {
        if (level == path.size())
            return copyReadColumn(name);
        const auto * node = path[level]->tryFindInOutputs(name);
        return node ? copy(level, node) : nullptr;
    }

    const ActionsDAG::Node * copyReadColumn(const String & name)
    {
        const auto & header = *read_step.getOutputHeader();
        const auto & read_columns = read_step.getAllColumnNames();
        if (!header.has(name) || std::ranges::find(read_columns, name) == read_columns.end()
            || !read_step.getStorageMetadata()->getColumns().hasColumnOrSubcolumn(GetColumnsOptions::AllPhysical, name))
            return nullptr;

        /// A column the PREWHERE computes under the name of a read column is not that column.
        const auto & type = header.getByName(name).type;
        for (const auto & node : target.getNodes())
            if (node.type != ActionsDAG::ActionType::INPUT && node.result_name == name)
                return nullptr;

        for (const auto * input : target.getInputs())
        {
            if (input->result_name == name)
            {
                if (!input->result_type->equals(*type))
                    return nullptr;
                read_inputs.insert(name);
                return input;
            }
        }

        read_inputs.insert(name);
        return &target.addInput(name, type);
    }

    const ActionsDAG::Node * copy(size_t level, const ActionsDAG::Node * node)
    {
        auto key = std::make_pair(level, node);
        if (auto it = copies.find(key); it != copies.end())
            return it->second;

        const ActionsDAG::Node * result = nullptr;
        switch (node->type)
        {
            case ActionsDAG::ActionType::INPUT:
                result = resolve(level + 1, node->result_name);
                if (result && !result->result_type->equals(*node->result_type))
                    result = nullptr;
                break;
            case ActionsDAG::ActionType::ALIAS: result = copy(level, node->children.front()); break;
            case ActionsDAG::ActionType::COLUMN:
                if (!node->column)
                    break;
                for (const auto & existing : target.getNodes())
                    if (existing.type == ActionsDAG::ActionType::COLUMN && existing.result_name == node->result_name && existing.column
                        && existing.result_type->equals(*node->result_type) && existing.column->getField() == node->column->getField())
                        result = &existing;
                if (!result && isNewName(node->result_name))
                    result = &target.addColumn(node->column, node->result_type, node->result_name, node->is_deterministic_constant);
                break;
            case ActionsDAG::ActionType::FUNCTION: {
                if (!node->function_base || !isNewName(node->result_name))
                    break;

                DataTypesWithConstInfo arguments;
                arguments.reserve(node->children.size());
                for (const auto * child : node->children)
                    arguments.push_back({child->result_type, child->column && isColumnConst(*child->column)});
                if (node->function_base->canThrow(arguments))
                    break;

                ActionsDAG::NodeRawConstPtrs children;
                for (const auto * child : node->children)
                {
                    const auto * copied = copy(level, child);
                    if (!copied)
                        return nullptr;
                    children.push_back(copied);
                }
                result = &target.addFunction(node->function_base, std::move(children), node->result_name);
                break;
            }
            default: break;
        }

        if (result)
            copies.emplace(key, result);
        return result;
    }

    const VectorWithMemoryTracking<const ActionsDAG *> & path;
    ActionsDAG & target;
    const ReadFromMergeTree & read_step;
    NameSet & read_inputs;
    MapWithMemoryTracking<std::pair<size_t, const ActionsDAG::Node *>, const ActionsDAG::Node *> copies;
};

struct BoundPrewhere
{
    PrewhereInfoPtr prewhere_info;
    /// The read column of a value that is one, else the name of the filter, which no primary key column has.
    String column_name;
    UInt64 value_hash = 0;
};

/// The PREWHERE with `__topKFilter` over the aggregated value as its first conjunct, or nothing.
std::optional<BoundPrewhere> buildPrewhere(
    const ReadFromMergeTree & read_step,
    const VectorWithMemoryTracking<const ActionsDAG *> & path,
    const String & value_name,
    const DataTypePtr & value_type,
    const TopKThresholdTrackerPtr & threshold_tracker)
{
    const auto & existing = read_step.getPrewhereInfo();
    ActionsDAG combined = existing ? existing->prewhere_actions.clone() : ActionsDAG();
    const ActionsDAG::Node * existing_filter = existing ? &combined.findInOutputs(existing->prewhere_column_name) : nullptr;

    NameSet read_inputs;
    ValueCopier copier(path, combined, read_step, read_inputs);
    const auto * value_node = copier.copyColumn(value_name);
    if (!value_node || !value_node->result_type->equals(*value_type))
        return {};

    /// The value must not depend on the block, which the filter makes smaller.
    if (ActionsDAG::cloneSubDAG({value_node}, /*remove_aliases=*/false).hasNonDeterministicOrStatefulFunctions())
        return {};

    auto filter_function = createInternalFunctionTopKFilterResolver(threshold_tracker);
    const auto * filter_node = &combined.addFunction(filter_function, {value_node}, {});
    if (hasNodeNamed(combined, filter_node->result_name, filter_node) || !copier.isNewNameForRead(filter_node->result_name))
        return {};

    BoundPrewhere result;
    result.column_name = value_node->type == ActionsDAG::ActionType::INPUT ? value_node->result_name : filter_node->result_name;
    result.value_hash = value_node->getHash();

    /// The read columns of the value stay in the output, as the steps above compute it again.
    auto & outputs = combined.getOutputs();
    const auto & header = *read_step.getOutputHeader();
    for (const auto * input : combined.getInputs())
        if (read_inputs.contains(input->result_name) && header.has(input->result_name)
            && std::ranges::find(outputs, input) == outputs.end())
            outputs.push_back(input);

    auto prewhere_info = std::make_shared<PrewhereInfo>();
    if (existing_filter)
    {
        /// The children of the root `and` become the steps of the PREWHERE in order, so the bound goes first.
        ActionsDAG::NodeRawConstPtrs conditions{filter_node};
        if (existing_filter->type == ActionsDAG::ActionType::FUNCTION && existing_filter->function_base
            && existing_filter->function_base->getName() == "and")
            conditions.insert(conditions.end(), existing_filter->children.begin(), existing_filter->children.end());
        else
            conditions.push_back(existing_filter);

        FunctionOverloadResolverPtr and_function = std::make_unique<FunctionToOverloadResolverAdaptor>(std::make_shared<FunctionAnd>());
        const auto * and_node = &combined.addFunction(and_function, std::move(conditions), {});
        if (hasNodeNamed(combined, and_node->result_name, and_node) || !copier.isNewNameForRead(and_node->result_name))
            return {};

        if (existing->remove_prewhere_column)
            std::erase(outputs, existing_filter);
        outputs.push_back(and_node);
        prewhere_info->prewhere_column_name = and_node->result_name;
    }
    else
    {
        outputs.push_back(filter_node);
        prewhere_info->prewhere_column_name = filter_node->result_name;
    }

    prewhere_info->prewhere_actions = std::move(combined);
    prewhere_info->remove_prewhere_column = true;
    prewhere_info->need_filter = !existing || existing->need_filter;
    result.prewhere_info = std::move(prewhere_info);
    return result;
}

}

size_t
tryOptimizeGroupByTopKByAggregate(QueryPlan::Node * parent_node, QueryPlan::Nodes & nodes, const Optimization::ExtraSettings & settings)
{
    /// Neither the tracker nor `__topKFilter` can be shipped to another server.
    if (settings.make_distributed_plan || settings.serialize_query_plan || settings.enable_parallel_replicas)
        return 0;

    /// The shape is Limit over Sorting over expressions over the aggregation, which `HAVING`, `WITH TOTALS` and the like break.
    auto * limit_step = typeid_cast<LimitStep *>(parent_node->step.get());
    if (!limit_step || limit_step->withTies() || limit_step->alwaysReadTillEnd() || parent_node->children.size() != 1)
        return 0;

    /// The query needs `LIMIT` plus `OFFSET` groups.
    const size_t limit = limit_step->getLimitForSorting();
    if (limit == 0 || limit > max_limit || (settings.max_limit_for_top_k_optimization && limit > settings.max_limit_for_top_k_optimization))
        return 0;

    auto * sorting_node = parent_node->children.front();
    auto * sorting_step = typeid_cast<SortingStep *>(sorting_node->step.get());
    if (!sorting_step || sorting_step->getType() != SortingStep::Type::Full || sorting_node->children.size() != 1)
        return 0;

    /// A second sort column would break the ties of the first one by a value the bound does not see.
    const auto & sort_description = sorting_step->getSortDescription();
    if (sort_description.size() != 1 || sort_description.front().collator || sort_description.front().with_fill)
        return 0;
    const int direction = sort_description.front().direction;

    String sort_column = sort_description.front().column_name;
    QueryPlan::Node * node = sorting_node->children.front();
    while (auto * expression_step = typeid_cast<ExpressionStep *>(node->step.get()))
    {
        const String * input = findForwardedInput(expression_step->getExpression(), sort_column);
        if (!input || expression_step->getExpression().hasArrayJoin() || node->children.size() != 1)
            return 0;
        sort_column = *input;
        node = node->children.front();
    }

    QueryPlan::Node * aggregating_node = node;
    auto * aggregating_step = typeid_cast<AggregatingStep *>(aggregating_node->step.get());
    if (!aggregating_step || aggregating_node->children.size() != 1 || !aggregating_step->isFinal() || aggregating_step->inOrder()
        || aggregating_step->isGroupingSets())
        return 0;

    const auto & params = aggregating_step->getParams();
    if (params.keys.empty() || params.overflow_row || params.only_merge || params.max_rows_to_group_by > 0 || params.top_k)
        return 0;

    /// Rows beyond the bound change neither `min(x)` nor `argMin(y, x)` of a result group, unless `y` is a skipped NULL.
    const String extremum = direction == 1 ? "min" : "max";
    const String arg_extremum = direction == 1 ? "argMin" : "argMax";
    const auto & input_header = *aggregating_step->getInputHeaders().front();

    String value_name;
    for (const auto & aggregate : params.aggregates)
        if (aggregate.column_name == sort_column && aggregate.function->getName() == extremum && aggregate.argument_names.size() == 1)
            value_name = aggregate.argument_names.front();
    if (value_name.empty())
        return 0;

    for (const auto & aggregate : params.aggregates)
    {
        if (!aggregate.parameters.empty())
            return 0;
        const String name = aggregate.function->getName();
        const auto & arguments = aggregate.argument_names;
        if (name == extremum && arguments.size() == 1 && arguments[0] == value_name)
            continue;
        if (name == arg_extremum && arguments.size() == 2 && arguments[1] == value_name
            && !removeLowCardinality(input_header.getByName(arguments[0]).type)->isNullable())
            continue;
        return 0;
    }

    /// The value is not `Nullable` and not a float, whose NaN the comparisons order unlike `min`.
    const auto & value_type = input_header.getByName(value_name).type;
    if (!TopKByAggregateBoundTransform::isSupportedValueType(*value_type))
        return 0;

    for (const auto & key : params.keys)
        if (!isSupportedKeyType(*input_header.getByName(key).type))
            return 0;

    /// The steps between the aggregation and the read see smaller blocks, so they must not depend on their blocks.
    VectorWithMemoryTracking<const ActionsDAG *> path;
    VectorWithMemoryTracking<FilterStep *> filter_steps;
    QueryPlan::Node * read_node = aggregating_node->children.front();
    while (true)
    {
        const ActionsDAG * dag = nullptr;
        if (auto * expression_step = typeid_cast<ExpressionStep *>(read_node->step.get()))
            dag = &expression_step->getExpression();
        else if (auto * filter_step = typeid_cast<FilterStep *>(read_node->step.get()))
        {
            dag = &filter_step->getExpression();
            filter_steps.push_back(filter_step);
        }
        else
            break;

        if (dependsOnItsBlock(*dag) || dag->hasArrayJoin() || read_node->children.size() != 1)
            return 0;
        path.push_back(dag);
        read_node = read_node->children.front();
    }

    /// `FINAL` must see every version of a row to choose the one that survives.
    auto * read_step = typeid_cast<ReadFromMergeTree *>(read_node->step.get());
    if (!read_step || read_step->isQueryWithFinal() || read_step->isParallelReadingFromReplicas()
        || read_step->isSelectedForTopKFilterOptimization())
        return 0;

    /// The conditions of the PREWHERE after the bound see smaller blocks too.
    if (read_step->getPrewhereInfo() && dependsOnItsBlock(read_step->getPrewhereInfo()->prewhere_actions))
        return 0;

    auto threshold_tracker = createTopKThresholdTracker(SortColumnDescription(value_name, direction, /*nulls_direction=*/1), *value_type);
    auto bound_prewhere = buildPrewhere(*read_step, path, value_name, value_type, threshold_tracker);
    if (!bound_prewhere)
    {
        LOG_TRACE(getLogger("optimizeGroupByTopKByAggregate"), "No dynamic filter: {} cannot be computed in PREWHERE", value_name);
        return 0;
    }

    SipHash hash;
    hash.update(std::string_view("group_by_top_k_by_aggregate"));
    hash.update(bound_prewhere->value_hash);
    hash.update(limit);
    hash.update(direction);
    for (const auto & key : params.keys)
    {
        hash.update(key);
        hash.update(input_header.getByName(key).type->getName());
    }
    for (const auto * dag : path)
        dag->updateHash(hash);

    auto initial_header = read_step->getOutputHeader();
    read_step->updatePrewhereInfo(bound_prewhere->prewhere_info);
    auto updated_header = read_step->getOutputHeader();
    if (!blocksHaveEqualStructure(*initial_header, *updated_header))
    {
        auto dag = ActionsDAG::makeConvertingActions(
            updated_header->getColumnsWithTypeAndName(),
            initial_header->getColumnsWithTypeAndName(),
            ActionsDAG::MatchColumnsMode::Name,
            read_step->getContext());

        auto & converting_node = nodes.emplace_back();
        converting_node.step = std::make_unique<ExpressionStep>(updated_header, std::move(dag));

        /// The reading node takes the converting step, so the node above does not have to be touched.
        read_node->children.push_back(&converting_node);
        std::swap(read_node->step, converting_node.step);
    }

    /// `where_clause` keeps the read from narrowing to the granules of the smallest rows, as a group needs all its rows.
    TopKFilterInfo info{
        bound_prewhere->column_name,
        value_type,
        /*num_sort_columns=*/1,
        limit,
        direction,
        /*where_clause=*/true,
        threshold_tracker,
        /*condition_hash=*/hash.get64()};
    read_step->setTopKColumn(info);

    /// The granules the filter drops depend on the rows of the others, so the query condition cache must not record them.
    read_step->disableTopKPrewhereQueryConditionCache();
    for (auto * filter_step : filter_steps)
        filter_step->resetConditionForQueryConditionCache();

    auto & bound_node = nodes.emplace_back();
    bound_node.step = std::make_unique<TopKByAggregateBoundStep>(
        aggregating_step->getInputHeaders().front(), value_name, params.keys, limit, threshold_tracker);
    bound_node.children = {aggregating_node->children.front()};
    aggregating_node->children.front() = &bound_node;

    return 0;
}

}
