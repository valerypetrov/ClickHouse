#pragma once

#include <Storages/TimeSeries/PrometheusQueryToSQL/SQLQueryPiece.h>


namespace DB::PrometheusQueryToSQL
{

struct ConverterContext;

/// Returns whether the specified string is the name of the PromQL function `info`.
inline bool isFunctionInfo(std::string_view function_name)
{
    return function_name == "info";
}

/// Applies the PromQL function `info(v instant-vector, [data-label-selector instant-vector])`.
/// It adds the data labels of the info series (by default `target_info`) matching each series of `v` by `instance` and `job`.
SQLQueryPiece applyFunctionInfo(const PrometheusQueryTree::Function * function_node, std::vector<SQLQueryPiece> && arguments, ConverterContext & context);

}
