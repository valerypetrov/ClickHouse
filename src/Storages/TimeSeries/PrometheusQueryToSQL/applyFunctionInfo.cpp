#include <Storages/TimeSeries/PrometheusQueryToSQL/applyFunctionInfo.h>

#include <Common/Exception.h>
#include <Common/re2.h>
#include <Parsers/ASTFunction.h>
#include <Parsers/ASTIdentifier.h>
#include <Parsers/ASTLiteral.h>
#include <Storages/TimeSeries/PrometheusQueryToSQL/ConverterContext.h>
#include <Storages/TimeSeries/PrometheusQueryToSQL/SelectQueryBuilder.h>
#include <Storages/TimeSeries/PrometheusQueryToSQL/fromSelector.h>
#include <Storages/TimeSeries/PrometheusQueryToSQL/makeNoDuplicateSeriesPerStepCheck.h>
#include <Storages/TimeSeries/PrometheusQueryToSQL/toVectorGrid.h>

#include <algorithm>
#include <unordered_set>


namespace DB::ErrorCodes
{
    extern const int CANNOT_EXECUTE_PROMQL_QUERY;
}


namespace DB::PrometheusQueryToSQL
{

namespace
{
    using Matcher = PrometheusQueryTree::Matcher;
    using MatcherList = PrometheusQueryTree::MatcherList;
    using MatcherType = PrometheusQueryTree::MatcherType;

    constexpr const char * kTargetInfo = "target_info";
    constexpr const char * kInstance = "instance";
    constexpr const char * kJob = "job";

    /// Columns of the intermediate queries built by info().
    constexpr const char * kIgnored = "info_ignored";
    constexpr const char * kInstanceColumn = "info_instance";
    constexpr const char * kJobColumn = "info_job";
    constexpr const char * kNameColumn = "info_name";
    constexpr const char * kTimestamps = "info_timestamps";
    constexpr const char * kLabels = "info_labels";
    constexpr const char * kTimestampsList = "info_timestamps_list";
    constexpr const char * kLabelsList = "info_labels_list";
    constexpr const char * kMaxTimestamps = "info_max_timestamps";
    constexpr const char * kStepLabels = "info_step_labels";
    constexpr const char * kNewGroups = "info_new_groups";

    ASTPtr identifier(const String & name)
    {
        return make_intrusive<ASTIdentifier>(name);
    }

    ASTPtr identifier(const String & table, const String & column)
    {
        return make_intrusive<ASTIdentifier>(Strings{table, column});
    }

    ASTPtr literal(Field value)
    {
        return make_intrusive<ASTLiteral>(std::move(value));
    }

    ASTPtr function(const String & name, ASTs arguments)
    {
        auto res = makeASTFunction(name);
        res->arguments->children = std::move(arguments);
        return res;
    }

    ASTPtr lambda(std::initializer_list<String> parameters, ASTPtr body)
    {
        return makeASTLambda(parameters, std::move(body));
    }

    /// Returns `arguments[0] OR arguments[1] OR ...`, or 0 for no arguments.
    ASTPtr anyOf(ASTs arguments)
    {
        if (arguments.empty())
            return literal(UInt64{0});
        if (arguments.size() == 1)
            return arguments.front();
        return function("or", std::move(arguments));
    }

    /// Prometheus anchors a regular expression of a matcher at both ends and lets the dot match a newline.
    ASTPtr matcherToAST(const Matcher & matcher, ASTPtr value)
    {
        switch (matcher.matcher_type)
        {
            case MatcherType::EQ:
                return makeASTFunction("equals", std::move(value), literal(matcher.label_value));
            case MatcherType::NE:
                return makeASTFunction("notEquals", std::move(value), literal(matcher.label_value));
            case MatcherType::RE:
                return makeASTFunction("match", std::move(value), literal("^(?s:" + matcher.label_value + ")$"));
            case MatcherType::NRE:
                return makeASTFunction("not", makeASTFunction("match", std::move(value), literal("^(?s:" + matcher.label_value + ")$")));
        }
        UNREACHABLE();
    }

    bool matcherMatchesEmptyString(const Matcher & matcher)
    {
        switch (matcher.matcher_type)
        {
            case MatcherType::EQ:
                return matcher.label_value.empty();
            case MatcherType::NE:
                return !matcher.label_value.empty();
            case MatcherType::RE:
            case MatcherType::NRE:
            {
                re2::RE2::Options options;
                options.set_log_errors(false);
                options.set_dot_nl(true);
                re2::RE2 regexp(matcher.label_value, options);
                bool matches = re2::RE2::FullMatch("", regexp);
                return (matcher.matcher_type == MatcherType::RE) ? matches : !matches;
            }
        }
        UNREACHABLE();
    }

    /// Returns `ifNull(timeSeriesExtractTag(group, <tag_name>), '')`.
    ASTPtr extractTag(const String & tag_name)
    {
        return makeASTFunction(
            "ifNull",
            makeASTFunction("timeSeriesExtractTag", identifier(ColumnNames::Group), literal(tag_name)),
            literal(String{}));
    }

    /// Returns `arrayExists(x -> isNotNull(x), values)`.
    ASTPtr hasAnyValue(ASTPtr values)
    {
        return makeASTFunction("arrayExists", lambda({"x"}, makeASTFunction("isNotNull", identifier("x"))), std::move(values));
    }

    /// Returns `arrayExists((v, k) -> <condition>, values, arrayEnumerate(values))`.
    ASTPtr existsStep(ASTPtr condition, const String & values_column)
    {
        return makeASTFunction(
            "arrayExists",
            lambda({"v", "k"}, std::move(condition)),
            identifier(values_column),
            makeASTFunction("arrayEnumerate", identifier(values_column)));
    }

    /// Returns `throwIf(<condition>, <message>) = 0` for a WHERE clause.
    ASTPtr throwIfCondition(ASTPtr condition, const String & message)
    {
        return makeASTFunction("equals", makeASTFunction("throwIf", std::move(condition), literal(message)), literal(UInt64{0}));
    }

    /// The labels the info series give to a base series at step `k`, without the labels the base series already has.
    ASTPtr makeAddedLabels()
    {
        ASTPtr info_labels = makeASTFunction(
            "arrayFlatten",
            makeASTFunction(
                "arrayMap",
                lambda({"w"}, makeASTFunction("arrayElement", identifier("w"), identifier("k"))),
                identifier(kStepLabels)));

        ASTPtr base_label_names = makeASTFunction(
            "arrayMap",
            lambda({"b"}, makeASTFunction("tupleElement", identifier("b"), literal(UInt64{1}))),
            makeASTFunction("timeSeriesGroupToTags", identifier(ColumnNames::Group)));

        return makeASTFunction(
            "arrayDistinct",
            makeASTFunction(
                "arrayFilter",
                lambda({"a"}, makeASTFunction("not", makeASTFunction("has", std::move(base_label_names),
                    makeASTFunction("tupleElement", identifier("a"), literal(UInt64{1}))))),
                std::move(info_labels)));
    }

    /// Prometheus wraps an expression evaluated at the same time at every step in a StepInvariantExpr (see preprocessExprHelper).
    bool isStepInvariant(const Node * node)
    {
        switch (node->node_type)
        {
            case NodeType::Scalar:
            case NodeType::StringLiteral:
                return true;
            case NodeType::InstantSelector:
            case NodeType::RangeSelector:
            case NodeType::Subquery:
                return false;
            case NodeType::Offset:
                return static_cast<const PrometheusQueryTree::Offset *>(node)->hasAtModifier();
            case NodeType::UnaryOperator:
            case NodeType::AggregationOperator:
                return isStepInvariant(node->children.back());
            case NodeType::BinaryOperator:
                return isStepInvariant(node->children.at(0)) && isStepInvariant(node->children.at(1));
            case NodeType::Function:
            {
                static const std::unordered_set<std::string_view> at_modifier_unsafe_functions = {
                    "days_in_month", "day_of_month", "day_of_week", "day_of_year", "hour", "minute", "month", "year",
                    "predict_linear", "time", "timestamp"};
                const auto & function_name = static_cast<const PrometheusQueryTree::Function *>(node)->function_name;
                return !at_modifier_unsafe_functions.contains(function_name) && std::ranges::all_of(node->children, isStepInvariant);
            }
        }
        UNREACHABLE();
    }

    /// Finds the first instant selector in the order Prometheus walks an expression (an aggregation's expression comes first).
    const PrometheusQueryTree::InstantSelector * findFirstSelector(const Node * node)
    {
        if (node->node_type == NodeType::InstantSelector)
            return static_cast<const PrometheusQueryTree::InstantSelector *>(node);

        auto children = node->children;
        if (node->node_type == NodeType::AggregationOperator && !children.empty())
            std::rotate(children.begin(), children.end() - 1, children.end());

        for (const auto * child : children)
        {
            if (const auto * selector = findFirstSelector(child))
                return selector;
        }
        return nullptr;
    }

    /// Prometheus selects the info series only in the time range of the first vector selector of the first argument,
    /// shifted by its offset and fixed by its @ modifier (see infoSelectHints in promql/info.go).
    std::pair<TimestampType, TimestampType> getInfoSamplesTimeRange(
        const Node * expression, TimestampType start_time, TimestampType end_time, DurationType lookback, const ConverterContext & context)
    {
        DurationType offset{0};
        if (const auto * selector = findFirstSelector(expression))
        {
            const Node * parent = selector->parent;
            if (parent && parent->node_type == NodeType::RangeSelector)
                parent = parent->parent;
            if (parent && parent->node_type == NodeType::Offset)
            {
                const auto * offset_node = static_cast<const PrometheusQueryTree::Offset *>(parent);
                offset = offset_node->offset_value.value_or(DurationType{0});
                if (offset_node->hasAtModifier())
                {
                    start_time = context.node_range_getter.get(offset_node->getExpression()).start_time + offset;
                    end_time = start_time;
                }
            }
        }
        return {start_time - lookback + 1 - offset, end_time - offset};
    }

    /// Returns the label selector of info(), Prometheus ignores an offset on it.
    const PrometheusQueryTree::InstantSelector * getLabelSelector(const Node * node)
    {
        if (node->node_type == NodeType::Offset && !static_cast<const PrometheusQueryTree::Offset *>(node)->hasAtModifier())
            node = node->children.at(0);
        if (node->node_type != NodeType::InstantSelector)
            throw Exception(ErrorCodes::CANNOT_EXECUTE_PROMQL_QUERY, "Function 'info' expects a label selector in argument #2");
        return static_cast<const PrometheusQueryTree::InstantSelector *>(node);
    }

    void checkArguments(const PrometheusQueryTree::Function * function_node, const std::vector<SQLQueryPiece> & arguments, const ConverterContext & context)
    {
        if (arguments.empty() || arguments.size() > 2)
        {
            throw Exception(ErrorCodes::CANNOT_EXECUTE_PROMQL_QUERY,
                            "Function 'info' expects 1 or 2 arguments, but was called with {} arguments", arguments.size());
        }

        for (const auto & argument : arguments)
        {
            if (argument.type != ResultType::INSTANT_VECTOR)
            {
                throw Exception(ErrorCodes::CANNOT_EXECUTE_PROMQL_QUERY,
                                "Function 'info' expects arguments of type {}, but expression {} has type {}",
                                ResultType::INSTANT_VECTOR, getPromQLText(argument, context), argument.type);
            }
        }

        if (arguments.size() == 2)
            getLabelSelector(function_node->getArguments().at(1));
    }
}


SQLQueryPiece applyFunctionInfo(
    const PrometheusQueryTree::Function * function_node, std::vector<SQLQueryPiece> && arguments, ConverterContext & context)
{
    checkArguments(function_node, arguments, context);

    if (arguments[0].store_method == StoreMethod::EMPTY)
        return SQLQueryPiece{function_node, ResultType::INSTANT_VECTOR, StoreMethod::EMPTY};

    auto node_range = context.node_range_getter.get(function_node);
    if (node_range.empty())
        return SQLQueryPiece{function_node, ResultType::INSTANT_VECTOR, StoreMethod::EMPTY};

    auto base = toVectorGrid(std::move(arguments[0]), context);

    /// The matchers which select the info series, and the ones whose metric names mark a base series as an info series itself.
    MatcherList label_matchers;
    if (arguments.size() == 2)
        label_matchers = getLabelSelector(function_node->getArguments().at(1))->matchers;

    MatcherList info_name_matchers;
    Strings data_label_names;
    bool drop_without_labels_if_info = false;
    bool drop_without_labels_if_no_info = false;
    for (const auto & matcher : label_matchers)
    {
        bool is_name = (matcher.label_name == kMetricName);
        if (is_name)
            info_name_matchers.push_back(matcher);
        else if (std::ranges::find(data_label_names, matcher.label_name) == data_label_names.end())
            data_label_names.push_back(matcher.label_name);

        /// Without matching base series Prometheus keeps the __name__ matchers among the data label matchers (promql/info.go:145).
        if (!matcherMatchesEmptyString(matcher))
        {
            drop_without_labels_if_no_info = true;
            if (!is_name)
                drop_without_labels_if_info = true;
        }
    }

    MatcherList info_selector_matchers = label_matchers;
    if (info_name_matchers.empty())
    {
        Matcher target_info{kMetricName, kTargetInfo, MatcherType::EQ};
        info_selector_matchers.insert(info_selector_matchers.begin(), target_info);
        if (arguments.size() == 1)
            info_name_matchers.push_back(target_info);
    }

    /// A selector must have a matcher not matching the empty string, every series has a metric name anyway.
    if (std::ranges::all_of(info_selector_matchers, matcherMatchesEmptyString))
        info_selector_matchers.push_back(Matcher{kMetricName, "", MatcherType::NE});

    PrometheusQueryTree::InstantSelector info_selector;
    info_selector.matchers = std::move(info_selector_matchers);
    String info_selector_text = info_selector.toString(*context.promql_tree);

    /// Step 1: the base series with their identifying labels, and whether their metric name marks them as info series.
    String base_table;
    {
        SelectQueryBuilder builder;
        builder.select_list.push_back(identifier(ColumnNames::Group));
        builder.select_list.push_back(identifier(ColumnNames::Values));

        ASTs ignored;
        for (const auto & matcher : info_name_matchers)
            ignored.push_back(matcherToAST(matcher, extractTag(kMetricName)));
        builder.select_list.push_back(anyOf(std::move(ignored)));
        builder.select_list.back()->setAlias(kIgnored);

        builder.select_list.push_back(extractTag(kInstance));
        builder.select_list.back()->setAlias(kInstanceColumn);
        builder.select_list.push_back(extractTag(kJob));
        builder.select_list.back()->setAlias(kJobColumn);

        context.subqueries.emplace_back(context.subqueries.size(), std::move(base.select_query), SQLSubqueryType::TABLE);
        builder.from_table = context.subqueries.back().name;

        context.subqueries.emplace_back(context.subqueries.size(), builder.getSelectQuery(), SQLSubqueryType::MATERIALIZED_TABLE);
        base_table = context.subqueries.back().name;
    }

    /// Step 2: the identifying label values of the base series which aren't info series, and the steps having any base series.
    String base_summary;
    {
        auto live = [&](const char * column)
        {
            return makeASTFunction(
                "and",
                makeASTFunction("not", identifier(kIgnored)),
                hasAnyValue(identifier(ColumnNames::Values)),
                makeASTFunction("notEquals", identifier(column), literal(String{})));
        };

        SelectQueryBuilder builder;
        builder.select_list.push_back(makeASTFunction(
            "tuple",
            makeASTFunction("groupUniqArrayIf", identifier(kInstanceColumn), live(kInstanceColumn)),
            makeASTFunction("groupUniqArrayIf", identifier(kJobColumn), live(kJobColumn)),
            makeASTFunction(
                "maxForEach",
                makeASTFunction(
                    "arrayMap", lambda({"x"}, makeASTFunction("isNotNull", identifier("x"))), identifier(ColumnNames::Values)))));
        builder.from_table = base_table;

        context.subqueries.emplace_back(context.subqueries.size(), builder.getSelectQuery(), SQLSubqueryType::SCALAR);
        base_summary = context.subqueries.back().name;
    }

    auto instance_values = [&] { return makeASTFunction("tupleElement", identifier(base_summary), literal(UInt64{1})); };
    auto job_values = [&] { return makeASTFunction("tupleElement", identifier(base_summary), literal(UInt64{2})); };
    auto base_steps = [&] { return makeASTFunction("tupleElement", identifier(base_summary), literal(UInt64{3})); };

    /// Prometheus fetches info series only if some base series has an identifying label (promql/info.go:145).
    auto has_info = [&]
    {
        return makeASTFunction("or", makeASTFunction("notEmpty", instance_values()), makeASTFunction("notEmpty", job_values()));
    };

    /// Step 3: the timestamp of the latest sample of each info series at each step.
    /// Prometheus evaluates a step-invariant info() at the first step only and repeats the result.
    const bool step_invariant = (arguments.size() == 1) && isStepInvariant(function_node->getArguments().at(0));
    auto info_time_range = getInfoSamplesTimeRange(
        function_node->getArguments().at(0),
        node_range.start_time,
        step_invariant ? node_range.start_time : node_range.end_time,
        node_range.window,
        context);
    auto info_series = toVectorGrid(fromSelectorSampleTimestamps(function_node, info_selector_text, info_time_range, context), context);

    /// Step 4: the info series matching the identifying label values of step 2, with their data labels.
    String info_table;
    {
        SelectQueryBuilder builder;
        builder.select_list.push_back(extractTag(kMetricName));
        builder.select_list.back()->setAlias(kNameColumn);
        builder.select_list.push_back(extractTag(kInstance));
        builder.select_list.back()->setAlias(kInstanceColumn);
        builder.select_list.push_back(extractTag(kJob));
        builder.select_list.back()->setAlias(kJobColumn);

        ASTPtr timestamps = identifier(ColumnNames::Values);
        if (step_invariant)
            timestamps = makeASTFunction(
                "arrayMap",
                lambda({"x"}, makeASTFunction("arrayElement", identifier(ColumnNames::Values), literal(UInt64{1}))),
                identifier(ColumnNames::Values));
        builder.select_list.push_back(std::move(timestamps));
        builder.select_list.back()->setAlias(kTimestamps);

        ASTPtr label_name = makeASTFunction("tupleElement", identifier("t"), literal(UInt64{1}));
        ASTPtr is_data_label = makeASTFunction("notEquals", label_name, literal(String{kMetricName}));
        if (!data_label_names.empty())
        {
            Array names(data_label_names.begin(), data_label_names.end());
            is_data_label = makeASTFunction("and", std::move(is_data_label), makeASTFunction("has", literal(std::move(names)), label_name->clone()));
        }
        builder.select_list.push_back(makeASTFunction(
            "arrayFilter",
            lambda({"t"}, std::move(is_data_label)),
            makeASTFunction("timeSeriesGroupToTags", identifier(ColumnNames::Group))));
        builder.select_list.back()->setAlias(kLabels);

        auto matches_values = [](ASTPtr values, ASTPtr && values_again, const char * column)
        {
            return makeASTFunction("or", makeASTFunction("empty", std::move(values)), makeASTFunction("has", std::move(values_again), identifier(column)));
        };
        builder.where = makeASTFunction(
            "and",
            has_info(),
            matches_values(instance_values(), instance_values(), kInstanceColumn),
            matches_values(job_values(), job_values(), kJobColumn));

        context.subqueries.emplace_back(context.subqueries.size(), std::move(info_series.select_query), SQLSubqueryType::TABLE);
        builder.from_table = context.subqueries.back().name;

        context.subqueries.emplace_back(context.subqueries.size(), builder.getSelectQuery(), SQLSubqueryType::TABLE);
        info_table = context.subqueries.back().name;
    }

    /// Step 5: the info series grouped by the metric name and the identifying labels.
    String signatures_table;
    {
        SelectQueryBuilder builder;
        for (const auto * column : {kNameColumn, kInstanceColumn, kJobColumn})
        {
            builder.select_list.push_back(identifier(column));
            builder.group_by.push_back(identifier(column));
        }
        builder.select_list.push_back(makeASTFunction("groupArray", identifier(kTimestamps)));
        builder.select_list.back()->setAlias(kTimestampsList);
        builder.select_list.push_back(makeASTFunction("groupArray", identifier(kLabels)));
        builder.select_list.back()->setAlias(kLabelsList);
        builder.select_list.push_back(makeASTFunction("maxForEach", identifier(kTimestamps)));
        builder.select_list.back()->setAlias(kMaxTimestamps);
        builder.from_table = info_table;

        context.subqueries.emplace_back(context.subqueries.size(), builder.getSelectQuery(), SQLSubqueryType::TABLE);
        signatures_table = context.subqueries.back().name;
    }

    /// Step 6: the data labels of the info series with the latest sample at each step, two such series at a step
    /// having base series is an error (promql/info.go:354-367).
    String step_labels_table;
    {
        auto is_latest = []
        {
            return lambda({"ts"}, makeASTFunction(
                "ifNull",
                makeASTFunction("equals", makeASTFunction("arrayElement", identifier("ts"), identifier("k")), identifier("m")),
                literal(UInt64{0})));
        };

        auto for_each_step = [] (ASTPtr body, const char * function_name)
        {
            return makeASTFunction(
                function_name,
                lambda({"m", "k"}, std::move(body)),
                identifier(kMaxTimestamps),
                makeASTFunction("arrayEnumerate", identifier(kMaxTimestamps)));
        };

        SelectQueryBuilder builder;
        builder.select_list.push_back(identifier(kInstanceColumn));
        builder.select_list.push_back(identifier(kJobColumn));

        ASTPtr winner_labels = makeASTFunction(
            "arrayElement",
            identifier(kLabelsList),
            makeASTFunction("arrayFirstIndex", is_latest(), identifier(kTimestampsList)));
        builder.select_list.push_back(makeASTFunction("groupArray", for_each_step(std::move(winner_labels), "arrayMap")));
        builder.select_list.back()->setAlias(kStepLabels);

        ASTPtr has_duplicates = for_each_step(
            makeASTFunction(
                "and",
                makeASTFunction("isNotNull", identifier("m")),
                makeASTFunction("arrayElement", base_steps(), identifier("k")),
                makeASTFunction(
                    "greater", makeASTFunction("arrayCount", is_latest(), identifier(kTimestampsList)), literal(UInt64{1}))),
            "arrayExists");

        auto tag = [](const String & name, const char * column) { return makeASTFunction("tuple", literal(name), identifier(column)); };
        ASTPtr signature_group = makeASTFunction(
            "timeSeriesTagsToGroup",
            makeASTFunction(
                "arrayFilter",
                lambda({"t"}, makeASTFunction("notEquals", makeASTFunction("tupleElement", identifier("t"), literal(UInt64{2})), literal(String{}))),
                makeASTFunction("array", tag(kMetricName, kNameColumn), tag(kInstance, kInstanceColumn), tag(kJob, kJobColumn))));

        builder.where = makeASTFunction(
            "equals",
            makeASTFunction("timeSeriesThrowDuplicateSeriesIf", std::move(has_duplicates), std::move(signature_group)),
            literal(UInt64{0}));

        builder.group_by.push_back(identifier(kInstanceColumn));
        builder.group_by.push_back(identifier(kJobColumn));
        builder.from_table = signatures_table;

        context.subqueries.emplace_back(context.subqueries.size(), builder.getSelectQuery(), SQLSubqueryType::TABLE);
        step_labels_table = context.subqueries.back().name;
    }

    /// Step 7: the base series joined with the data labels of the info series having the same identifying labels.
    String joined_table;
    {
        SelectQueryBuilder builder;
        for (const auto * column : {ColumnNames::Group, ColumnNames::Values, kIgnored})
        {
            builder.select_list.push_back(identifier(base_table, column));
            builder.select_list.back()->setAlias(column);
        }
        builder.select_list.push_back(identifier(step_labels_table, kStepLabels));
        builder.select_list.back()->setAlias(kStepLabels);

        builder.from_table = base_table;
        builder.join_table = step_labels_table;
        builder.join_kind = JoinKind::Left;
        builder.join_on = makeASTFunction(
            "and",
            makeASTFunction("equals", identifier(base_table, kInstanceColumn), identifier(step_labels_table, kInstanceColumn)),
            makeASTFunction("equals", identifier(base_table, kJobColumn), identifier(step_labels_table, kJobColumn)));

        context.subqueries.emplace_back(context.subqueries.size(), builder.getSelectQuery(), SQLSubqueryType::TABLE);
        joined_table = context.subqueries.back().name;
    }

    /// Step 8: the group of each base series at each step, NULL where a data label matcher drops a series without
    /// added labels (promql/info.go:424-440).
    String new_groups_table;
    {
        ASTPtr drop_without_labels = literal(UInt64{drop_without_labels_if_info});
        if (drop_without_labels_if_info != drop_without_labels_if_no_info)
            drop_without_labels = makeASTFunction(
                "if", has_info(), literal(UInt64{drop_without_labels_if_info}), literal(UInt64{drop_without_labels_if_no_info}));

        ASTPtr enriched_group = makeASTFunction(
            "if",
            makeASTFunction("and", makeASTFunction("empty", makeAddedLabels()), std::move(drop_without_labels)),
            literal(Field{}),
            makeASTFunction(
                "timeSeriesTagsToGroup",
                makeASTFunction("arrayConcat", makeASTFunction("timeSeriesGroupToTags", identifier(ColumnNames::Group)), makeAddedLabels())));

        ASTPtr new_group = makeASTFunction(
            "if",
            makeASTFunction("isNull", identifier("v")),
            literal(Field{}),
            makeASTFunction("if", identifier(kIgnored), identifier(ColumnNames::Group), std::move(enriched_group)));

        SelectQueryBuilder builder;
        builder.select_list.push_back(identifier(ColumnNames::Group));
        builder.select_list.push_back(identifier(ColumnNames::Values));
        builder.select_list.push_back(makeASTFunction(
            "arrayMap",
            lambda({"v", "k"}, std::move(new_group)),
            identifier(ColumnNames::Values),
            makeASTFunction("arrayEnumerate", identifier(ColumnNames::Values))));
        builder.select_list.back()->setAlias(kNewGroups);

        ASTPtr has_conflict = makeASTFunction(
            "notEquals",
            makeASTFunction("length", makeAddedLabels()),
            makeASTFunction(
                "length",
                makeASTFunction(
                    "arrayDistinct",
                    makeASTFunction(
                        "arrayMap",
                        lambda({"c"}, makeASTFunction("tupleElement", identifier("c"), literal(UInt64{1}))),
                        makeAddedLabels()))));

        builder.where = throwIfCondition(
            existsStep(
                makeASTFunction(
                    "and",
                    makeASTFunction("isNotNull", identifier("v")),
                    makeASTFunction("not", identifier(kIgnored)),
                    std::move(has_conflict)),
                ColumnNames::Values),
            "Function 'info' found conflicting values of a label in different info metrics");

        /// Prometheus fails on a label selector with two __name__ matchers once it fetches the info series (promql/info.go:170-176).
        if (info_name_matchers.size() > 1)
        {
            builder.where = makeASTFunction(
                "and",
                std::move(builder.where),
                throwIfCondition(has_info(), "Function 'info' doesn't support more than one __name__ matcher in the label selector"));
        }

        builder.from_table = joined_table;

        context.subqueries.emplace_back(context.subqueries.size(), builder.getSelectQuery(), SQLSubqueryType::TABLE);
        new_groups_table = context.subqueries.back().name;
    }

    /// Step 9: one row for each new group of a base series, with the values of the steps having that group.
    String exploded_table;
    {
        SelectQueryBuilder builder;
        builder.select_list.push_back(makeASTFunction(
            "arrayJoin",
            makeASTFunction(
                "arrayDistinct",
                makeASTFunction(
                    "arrayMap",
                    lambda({"g"}, makeASTFunction("assumeNotNull", identifier("g"))),
                    makeASTFunction("arrayFilter", lambda({"g"}, makeASTFunction("isNotNull", identifier("g"))), identifier(kNewGroups))))));
        builder.select_list.back()->setAlias(ColumnNames::NewGroup);

        builder.select_list.push_back(makeASTFunction(
            "arrayMap",
            lambda({"x", "g"}, makeASTFunction(
                "if",
                makeASTFunction("ifNull", makeASTFunction("equals", identifier("g"), identifier(ColumnNames::NewGroup)), literal(UInt64{0})),
                identifier("x"),
                literal(Field{}))),
            identifier(ColumnNames::Values),
            identifier(kNewGroups)));
        builder.select_list.back()->setAlias(ColumnNames::Values);

        builder.from_table = new_groups_table;

        context.subqueries.emplace_back(context.subqueries.size(), builder.getSelectQuery(), SQLSubqueryType::TABLE);
        exploded_table = context.subqueries.back().name;
    }

    /// Step 10: series with the same labels are merged step by step, two values at the same step is an error.
    ASTPtr merging_query;
    {
        SelectQueryBuilder builder;
        builder.select_list.push_back(identifier(ColumnNames::NewGroup));
        builder.select_list.push_back(makeNoDuplicateSeriesPerStepValues(identifier(ColumnNames::Values)));
        builder.select_list.back()->setAlias(ColumnNames::Values);
        builder.from_table = exploded_table;
        builder.group_by.push_back(identifier(ColumnNames::NewGroup));
        builder.having = makeNoDuplicateSeriesPerStepCheck(
            identifier(exploded_table, ColumnNames::Values), identifier(ColumnNames::NewGroup));
        merging_query = builder.getSelectQuery();
    }

    /// Step 11: rename the columns.
    SelectQueryBuilder builder;
    builder.select_list.push_back(identifier(ColumnNames::NewGroup));
    builder.select_list.back()->setAlias(ColumnNames::Group);
    builder.select_list.push_back(identifier(ColumnNames::Values));
    context.subqueries.emplace_back(context.subqueries.size(), std::move(merging_query), SQLSubqueryType::TABLE);
    builder.from_table = context.subqueries.back().name;

    SQLQueryPiece res = base;
    res.node = function_node;
    res.select_query = builder.getSelectQuery();
    return res;
}

}
