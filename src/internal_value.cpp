#include "internal_value.h"

#include "expression_evaluator.h"
#include "generic_adapters.h"
#include "helpers.h"
#include "value_visitors.h"

#include <algorithm>
#include <cctype>
#include <stdexcept>
#include <unordered_set>
#include <utility>
#include <vector>

namespace jinja2
{

std::atomic_uint64_t UserCallable::m_gen{};

bool Value::IsEqual(const Value& rhs) const
{
    return this->m_data == rhs.m_data;
}

bool operator==(const Value& lhs, const Value& rhs)
{
    return lhs.IsEqual(rhs);
}

bool operator!=(const Value& lhs, const Value& rhs)
{
    return !(lhs == rhs);
}

bool operator==(const GenericMap& lhs, const GenericMap& rhs)
{
    auto* lhsAccessor = lhs.GetAccessor();
    auto* rhsAccessor = rhs.GetAccessor();
    return lhsAccessor && rhsAccessor && lhsAccessor->IsEqual(*rhsAccessor);
}

bool operator!=(const GenericMap& lhs, const GenericMap& rhs)
{
    return !(lhs == rhs);
}

bool operator==(const UserCallable& lhs, const UserCallable& rhs)
{
    // TODO: rework
    return lhs.IsEqual(rhs);
}

bool operator!=(const UserCallable& lhs, const UserCallable& rhs)
{
    return !(lhs == rhs);
}

bool operator==(const types::ValuePtr<UserCallable>& lhs, const types::ValuePtr<UserCallable>& rhs)
{
    if (lhs && rhs)
        return *lhs == *rhs;
    if ((lhs && !rhs) || (!lhs && rhs))
        return false;
    return true;
}

bool operator!=(const types::ValuePtr<UserCallable>& lhs, const types::ValuePtr<UserCallable>& rhs)
{
    return !(lhs == rhs);
}

bool operator==(const types::ValuePtr<ValuesMap>& lhs, const types::ValuePtr<ValuesMap>& rhs)
{
    if (lhs && rhs)
        return *lhs == *rhs;
    if ((lhs && !rhs) || (!lhs && rhs))
        return false;
    return true;
}

bool operator!=(const types::ValuePtr<ValuesMap>& lhs, const types::ValuePtr<ValuesMap>& rhs)
{
    return !(lhs == rhs);
}

bool operator==(const types::ValuePtr<Value>& lhs, const types::ValuePtr<Value>& rhs)
{
    if (lhs && rhs)
        return *lhs == *rhs;
    if ((lhs && !rhs) || (!lhs && rhs))
        return false;
    return true;
}

bool operator!=(const types::ValuePtr<Value>& lhs, const types::ValuePtr<Value>& rhs)
{
    return !(lhs == rhs);
}

bool operator==(const types::ValuePtr<std::vector<Value>>& lhs, const types::ValuePtr<std::vector<Value>>& rhs)
{
    if (lhs && rhs)
        return *lhs == *rhs;
    if ((lhs && !rhs) || (!lhs && rhs))
        return false;
    return true;
}

bool operator!=(const types::ValuePtr<std::vector<Value>>& lhs, const types::ValuePtr<std::vector<Value>>& rhs)
{
    return !(lhs == rhs);
}

bool InternalValue::IsEqual(const InternalValue &other) const
{
    if (m_data != other.m_data)
        return false;
    return m_parentData == other.m_parentData;
}

InternalValue Value2IntValue(const Value& val);
InternalValue Value2IntValue(Value&& val);

namespace
{

//! Compute Python slice.indices() semantics for a sequence of length len.
bool SliceIndices(int64_t len, const Slice& slice, int64_t& start, int64_t& stop, int64_t& step)
{
    step = slice.step.value_or(1);
    if (step == 0)
        return false;

    int64_t lower, upper;
    if (step < 0)
    {
        lower = -1;
        upper = len - 1;
    }
    else
    {
        lower = 0;
        upper = len;
    }

    auto clamp = [&](int64_t v) {
        if (v < lower) return lower;
        if (v > upper) return upper;
        return v;
    };

    if (slice.start)
    {
        int64_t v = *slice.start;
        if (v < 0)
            v += len;
        start = clamp(v);
    }
    else
    {
        start = step < 0 ? upper : lower;
    }

    if (slice.stop)
    {
        int64_t v = *slice.stop;
        if (v < 0)
            v += len;
        stop = clamp(v);
    }
    else
    {
        stop = step < 0 ? lower : upper;
    }

    return true;
}

template<typename T>
void AppendSlicedRange(InternalValueList& out, std::vector<T>&& items, int64_t start, int64_t stop, int64_t step)
{
    if (step > 0)
    {
        for (int64_t i = start; i < stop; i += step)
            out.push_back(std::move(items[static_cast<size_t>(i)]));
    }
    else
    {
        for (int64_t i = start; i > stop; i += step)
            out.push_back(std::move(items[static_cast<size_t>(i)]));
    }
}

} // namespace

namespace
{

/// Python str-method implementations for `recv.method(args)` lookups.
/// The bound receiver string is captured by value so the callable stays
/// valid after the subscript expression finishes.
InternalValue InvokePyStringMethod(const std::string& method, const std::string& str,
                                   const CallParams& params, RenderContext& context)
{
    auto hasArg = [&](size_t i) { return i < params.posParams.size(); };
    auto strArg = [&](size_t i) -> std::string {
        return hasArg(i) ? AsString(params.posParams[i]) : std::string();
    };
    auto intArg = [&](size_t i, int64_t def = 0) -> int64_t {
        return hasArg(i) ? ConvertToInt(params.posParams[i], def) : def;
    };
    auto strResult = [](std::string s) { return InternalValue(TargetString(std::move(s))); };
    auto boolResult = [](bool v) { return InternalValue(v); };
    auto intResult = [](int64_t v) { return InternalValue(v); };
    auto listResult = [](InternalValueList items) {
        return InternalValue(ListAdapter::CreateAdapter(std::move(items)));
    };

    if (method == "upper" || method == "lower" || method == "capitalize" || method == "title")
    {
        std::string r = str;
        if (method == "upper")
        {
            for (auto& c : r) c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
        }
        else if (method == "lower")
        {
            for (auto& c : r) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
        }
        else if (method == "capitalize")
        {
            bool first = true;
            for (auto& c : r)
            {
                if (first && std::isalpha(static_cast<unsigned char>(c)))
                {
                    c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
                    first = false;
                }
                else
                {
                    c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
                }
            }
        }
        else // title
        {
            bool boundary = true;
            for (auto& c : r)
            {
                if (std::isalpha(static_cast<unsigned char>(c)))
                {
                    c = static_cast<char>(boundary ? std::toupper(static_cast<unsigned char>(c))
                                                   : std::tolower(static_cast<unsigned char>(c)));
                    boundary = false;
                }
                else
                {
                    boundary = true;
                }
            }
        }
        return strResult(std::move(r));
    }

    if (method == "strip" || method == "lstrip" || method == "rstrip")
    {
        const std::string chars = hasArg(0) ? strArg(0) : std::string();
        auto isWs = [](char c) {
            return c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\v' || c == '\f';
        };
        auto inSet = [&](char c) {
            return chars.empty() ? isWs(c) : chars.find(c) != std::string::npos;
        };
        size_t b = 0, e = str.size();
        if (method != "rstrip")
            while (b < e && inSet(str[b])) ++b;
        if (method != "lstrip")
            while (e > b && inSet(str[e - 1])) --e;
        return strResult(str.substr(b, e - b));
    }

    if (method == "split" || method == "rsplit")
    {
        const bool hasSep = hasArg(0) && !IsEmpty(params.posParams[0]);
        const std::string sep = hasSep ? strArg(0) : std::string();
        const int64_t maxsplit = intArg(1, -1);
        InternalValueList items;
        auto isWs = [](char c) {
            return c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\v' || c == '\f';
        };

        if (method == "rsplit" && hasSep && !sep.empty() && maxsplit > 0)
        {
            // Split from the right at most maxsplit times.
            std::vector<std::pair<size_t, size_t>> parts; // (start,end) of right-side pieces
            size_t pos = str.size();
            int64_t splits = 0;
            while (splits < maxsplit)
            {
                if (pos < sep.size()) break;
                size_t found = str.rfind(sep, pos - sep.size());
                if (found == std::string::npos) break;
                parts.emplace_back(found + sep.size(), pos);
                pos = found;
                ++splits;
            }
            // left remainder is str[0,pos)
            std::vector<std::string> rev;
            rev.push_back(str.substr(0, pos));
            for (auto it = parts.rbegin(); it != parts.rend(); ++it)
                rev.push_back(str.substr(it->first, it->second - it->first));
            for (auto& p : rev)
                items.push_back(InternalValue(TargetString(std::move(p))));
            return listResult(std::move(items));
        }

        if (!hasSep)
        {
            // Whitespace split: runs collapse, ends are trimmed, and the
            // remainder after maxsplit keeps its original spacing.
            size_t pos = 0;
            int64_t splits = 0;
            while (pos < str.size())
            {
                while (pos < str.size() && isWs(str[pos])) ++pos;
                if (pos >= str.size()) break;
                const size_t tokStart = pos;
                while (pos < str.size() && !isWs(str[pos])) ++pos;
                if (maxsplit >= 0 && splits == maxsplit)
                {
                    items.push_back(InternalValue(TargetString(str.substr(tokStart))));
                    return listResult(std::move(items));
                }
                items.push_back(InternalValue(TargetString(str.substr(tokStart, pos - tokStart))));
                ++splits;
            }
        }
        else if (!sep.empty())
        {
            size_t pos = 0;
            int64_t splits = 0;
            while (pos <= str.size())
            {
                size_t found = str.find(sep, pos);
                if (found == std::string::npos || (maxsplit >= 0 && splits >= maxsplit))
                {
                    items.push_back(InternalValue(TargetString(str.substr(pos))));
                    break;
                }
                items.push_back(InternalValue(TargetString(str.substr(pos, found - pos))));
                pos = found + sep.size();
                ++splits;
            }
        }
        else
        {
            // Python raises ValueError for an empty separator.
            throw std::runtime_error("empty separator");
        }
        return listResult(std::move(items));
    }

    if (method == "replace")
    {
        const std::string from = strArg(0);
        const std::string to = strArg(1);
        if (from.empty())
            return strResult(str);
        const int64_t count = intArg(2, -1);
        std::string r;
        r.reserve(str.size());
        size_t pos = 0;
        int64_t n = 0;
        for (;;)
        {
            size_t found = str.find(from, pos);
            if (found == std::string::npos || (count >= 0 && n >= count))
            {
                r.append(str, pos, std::string::npos);
                break;
            }
            r.append(str, pos, found - pos);
            r += to;
            pos = found + from.size();
            ++n;
        }
        return strResult(std::move(r));
    }

    if (method == "join")
    {
        if (!hasArg(0))
            return strResult(str);
        bool isConverted = false;
        ListAdapter items = ConvertToList(params.posParams[0], isConverted);
        if (!isConverted)
            return InternalValue();
        std::string r;
        bool first = true;
        for (const auto& item : items)
        {
            if (!first) r += str;
            first = false;
            auto ts = context.GetRendererCallback()->GetAsTargetString(item);
            if (auto* s = GetIf<std::string>(&ts))
                r += *s;
            else if (auto* w = GetIf<std::wstring>(&ts))
                r += ConvertString<std::string>(*w);
        }
        return strResult(std::move(r));
    }

    if (method == "count")
    {
        const std::string sub = strArg(0);
        if (sub.empty())
            return intResult(static_cast<int64_t>(str.size()) + 1);
        int64_t n = 0;
        size_t pos = 0;
        while ((pos = str.find(sub, pos)) != std::string::npos)
        {
            ++n;
            pos += sub.size();
        }
        return intResult(n);
    }

    if (method == "find" || method == "index")
    {
        const std::string sub = strArg(0);
        const size_t start = static_cast<size_t>(std::max<int64_t>(0, intArg(1)));
        size_t found = str.find(sub, start);
        if (found == std::string::npos)
            return method == "find" ? intResult(-1) : InternalValue();
        return intResult(static_cast<int64_t>(found));
    }

    if (method == "startswith" || method == "endswith")
    {
        const std::string sub = strArg(0);
        const bool ok = method == "startswith"
            ? str.compare(0, sub.size(), sub) == 0
            : (str.size() >= sub.size() && str.compare(str.size() - sub.size(), sub.size(), sub) == 0);
        return boolResult(ok);
    }

    if (method == "zfill")
    {
        const int64_t width = intArg(0);
        std::string r = str;
        bool neg = !r.empty() && r.front() == '-';
        size_t digits = r.size() - (neg ? 1 : 0);
        if (static_cast<int64_t>(digits) < width)
        {
            std::string pad(static_cast<size_t>(width) - digits, '0');
            r = neg ? "-" + pad + r.substr(1) : pad + r;
        }
        return strResult(std::move(r));
    }

    if (method == "center" || method == "ljust" || method == "rjust")
    {
        const int64_t width = intArg(0);
        const std::string fill = hasArg(1) && !strArg(1).empty() ? strArg(1).substr(0, 1) : " ";
        if (static_cast<int64_t>(str.size()) >= width)
            return strResult(str);
        const size_t pad = static_cast<size_t>(width) - str.size();
        if (method == "ljust")
            return strResult(str + std::string(pad, fill[0]));
        if (method == "rjust")
            return strResult(std::string(pad, fill[0]) + str);
        const size_t lp = pad / 2;
        const size_t rp = pad - lp;
        return strResult(std::string(lp, fill[0]) + str + std::string(rp, fill[0]));
    }

    if (method == "partition" || method == "rpartition")
    {
        const std::string sep = strArg(0);
        size_t found = method == "partition" ? str.find(sep) : str.rfind(sep);
        InternalValueList items;
        if (found == std::string::npos || sep.empty())
        {
            items.push_back(InternalValue(TargetString(str)));
            items.push_back(InternalValue(TargetString(std::string())));
            items.push_back(InternalValue(TargetString(std::string())));
        }
        else
        {
            items.push_back(InternalValue(TargetString(str.substr(0, found))));
            items.push_back(InternalValue(TargetString(sep)));
            items.push_back(InternalValue(TargetString(str.substr(found + sep.size()))));
        }
        return listResult(std::move(items));
    }

    if (method == "removeprefix" || method == "removesuffix")
    {
        const std::string sub = strArg(0);
        if (method == "removeprefix" && str.compare(0, sub.size(), sub) == 0)
            return strResult(str.substr(sub.size()));
        if (method == "removesuffix" && str.size() >= sub.size() &&
            str.compare(str.size() - sub.size(), sub.size(), sub) == 0)
            return strResult(str.substr(0, str.size() - sub.size()));
        return strResult(str);
    }

    if (method == "isalpha" || method == "isdigit" || method == "isalnum" ||
        method == "isspace" || method == "isnumeric" || method == "isupper" ||
        method == "islower" || method == "istitle")
    {
        bool result = !str.empty();
        if (method == "isdigit" || method == "isnumeric")
        {
            for (char c : str)
                if (!std::isdigit(static_cast<unsigned char>(c))) { result = false; break; }
        }
        else if (method == "isalpha")
        {
            for (char c : str)
                if (!std::isalpha(static_cast<unsigned char>(c))) { result = false; break; }
        }
        else if (method == "isalnum")
        {
            for (char c : str)
                if (!std::isalnum(static_cast<unsigned char>(c))) { result = false; break; }
        }
        else if (method == "isspace")
        {
            for (char c : str)
                if (!std::isspace(static_cast<unsigned char>(c))) { result = false; break; }
        }
        else if (method == "isupper")
        {
            bool hasCased = false;
            for (char c : str)
            {
                if (std::isalpha(static_cast<unsigned char>(c)))
                {
                    hasCased = true;
                    if (!std::isupper(static_cast<unsigned char>(c))) { result = false; break; }
                }
            }
            result = result && hasCased;
        }
        else if (method == "islower")
        {
            bool hasCased = false;
            for (char c : str)
            {
                if (std::isalpha(static_cast<unsigned char>(c)))
                {
                    hasCased = true;
                    if (!std::islower(static_cast<unsigned char>(c))) { result = false; break; }
                }
            }
            result = result && hasCased;
        }
        else // istitle
        {
            bool boundary = true;
            bool seenAlpha = false;
            for (char c : str)
            {
                if (std::isalpha(static_cast<unsigned char>(c)))
                {
                    seenAlpha = true;
                    const bool up = std::isupper(static_cast<unsigned char>(c)) != 0;
                    if (up != boundary) { result = false; break; }
                    boundary = false;
                }
                else
                {
                    boundary = true;
                }
            }
            result = result && seenAlpha;
        }
        return boolResult(result);
    }

    return InternalValue();
}

bool IsPyStringMethod(const std::string& method)
{
    static const std::unordered_set<std::string> kMethods = {
        "upper", "lower", "capitalize", "title",
        "strip", "lstrip", "rstrip",
        "split", "rsplit", "replace", "join",
        "count", "find", "index", "startswith", "endswith",
        "zfill", "center", "ljust", "rjust",
        "partition", "rpartition", "removeprefix", "removesuffix",
        "isalpha", "isdigit", "isalnum", "isspace", "isnumeric",
        "isupper", "islower", "istitle"
    };
    return kMethods.count(method) != 0;
}

/// dict-method implementations for `recv.method(args)` lookups.
nonstd::optional<InternalValue> MakeMapMethodCallable(const std::string& method, const MapAdapter& map)
{
    if (method == "get")
    {
        return InternalValue(Callable(Callable::GlobalFunc,
            [map](const CallParams& params, RenderContext&) -> InternalValue {
                const std::string key = params.posParams.empty() ? std::string() : AsString(params.posParams[0]);
                if (map.HasValue(key))
                    return map.GetValueByName(key);
                if (params.posParams.size() > 1)
                    return params.posParams[1];
                return InternalValue(NoneValue{});
            }));
    }
    if (method == "keys")
    {
        auto keys = map.GetKeys();
        return InternalValue(Callable(Callable::GlobalFunc,
            [keys = std::move(keys)](const CallParams&, RenderContext&) -> InternalValue {
                return InternalValue(ListAdapter::CreateAdapter(
                    keys.size(), [keys](size_t idx) { return InternalValue(TargetString(keys[idx])); }));
            }));
    }
    if (method == "values")
    {
        auto keys = map.GetKeys();
        return InternalValue(Callable(Callable::GlobalFunc,
            [map, keys = std::move(keys)](const CallParams&, RenderContext&) -> InternalValue {
                InternalValueList items;
                items.reserve(keys.size());
                for (const auto& k : keys)
                    items.push_back(map.GetValueByName(k));
                return InternalValue(ListAdapter::CreateAdapter(std::move(items)));
            }));
    }
    if (method == "items")
    {
        auto keys = map.GetKeys();
        return InternalValue(Callable(Callable::GlobalFunc,
            [map, keys = std::move(keys)](const CallParams&, RenderContext&) -> InternalValue {
                InternalValueList items;
                items.reserve(keys.size());
                for (const auto& k : keys)
                    items.push_back(InternalValue(KeyValuePair{ k, map.GetValueByName(k) }));
                return InternalValue(ListAdapter::CreateAdapter(std::move(items)));
            }));
    }
    return nonstd::optional<InternalValue>();
}

} // namespace

struct SubscriptionVisitor : public visitors::BaseVisitor<>
{
    using BaseVisitor<>::operator();

    template<typename CharT>
    InternalValue operator()(const MapAdapter& values, const std::basic_string<CharT>& fieldName) const
    {
        auto field = ConvertString<std::string>(fieldName);
        if (auto method = MakeMapMethodCallable(field, values))
            return std::move(*method);
        if (!values.HasValue(field))
            return InternalValue();

        return values.GetValueByName(field);
    }

    template<typename CharT>
    InternalValue operator()(const MapAdapter& values, const nonstd::basic_string_view<CharT>& fieldName) const
    {
        auto field = ConvertString<std::string>(fieldName);
        if (auto method = MakeMapMethodCallable(field, values))
            return std::move(*method);
        if (!values.HasValue(field))
            return InternalValue();

        return values.GetValueByName(field);
    }

    // Python str methods ('abc'.upper(), 'a,b'.split(','), ...) resolve
    // through attribute lookup; unknown attributes stay undefined.
    template<typename CharT>
    InternalValue operator()(std::basic_string<CharT> value, const std::basic_string<CharT>& fieldName) const
    {
        auto field = ConvertString<std::string>(fieldName);
        if (IsPyStringMethod(field))
        {
            return InternalValue(Callable(Callable::GlobalFunc,
                [method = std::move(field), str = ConvertString<std::string>(value)](
                    const CallParams& params, RenderContext& context) -> InternalValue {
                    return InvokePyStringMethod(method, str, params, context);
                }));
        }
        return TargetString(std::move(value));
    }

    template<typename CharT>
    InternalValue operator()(const nonstd::basic_string_view<CharT>& str, const std::basic_string<CharT>& fieldName) const
    {
        auto field = ConvertString<std::string>(fieldName);
        if (IsPyStringMethod(field))
        {
            return InternalValue(Callable(Callable::GlobalFunc,
                [method = std::move(field), str = ConvertString<std::string>(
                    std::basic_string<CharT>(str.begin(), str.end()))](
                    const CallParams& params, RenderContext& context) -> InternalValue {
                    return InvokePyStringMethod(method, str, params, context);
                }));
        }
        return InternalValue();
    }

    template<typename CharT>
    InternalValue operator()(const std::basic_string<CharT>& str, const nonstd::basic_string_view<CharT>& fieldName) const
    {
        return (*this)(str, std::basic_string<CharT>(fieldName.begin(), fieldName.end()));
    }

    template<typename CharT>
    InternalValue operator()(const nonstd::basic_string_view<CharT>& str, const nonstd::basic_string_view<CharT>& fieldName) const
    {
        return (*this)(str, std::basic_string<CharT>(fieldName.begin(), fieldName.end()));
    }

    InternalValue operator()(const ListAdapter& values, int64_t index) const
    {
        // Python negative indexing wraps around the end.
        const int64_t size = static_cast<int64_t>(values.GetSize().value_or(0));
        if (index < 0)
            index += size;
        if (index < 0 || index >= size)
            return InternalValue();

        return values.GetValueByIndex(index);
    }

    InternalValue operator()(const MapAdapter& /*values*/, int64_t /*index*/) const { return InternalValue(); }

    template<typename CharT>
    InternalValue operator()(const std::basic_string<CharT>& str, int64_t index) const
    {
        // Python negative indexing wraps around the end.
        const int64_t size = static_cast<int64_t>(str.size());
        if (index < 0)
            index += size;
        if (index < 0 || static_cast<size_t>(index) >= str.size())
            return InternalValue();

        std::basic_string<CharT> resultStr(1, str[static_cast<size_t>(index)]);
        return TargetString(std::move(resultStr));
    }

    template<typename CharT>
    InternalValue operator()(const nonstd::basic_string_view<CharT>& str, int64_t index) const
    {
        // std::cout << "operator() (const std::basic_string<CharT>& str, int64_t index)" << ": index = " << index << std::endl;
        const int64_t size = static_cast<int64_t>(str.size());
        if (index < 0)
            index += size;
        if (index < 0 || static_cast<size_t>(index) >= str.size())
            return InternalValue();

        std::basic_string<CharT> result(1, str[static_cast<size_t>(index)]);
        return TargetString(std::move(result));
    }

    InternalValue operator()(const ListAdapter& values, const Slice& slice) const
    {
        auto items = values.ToValueList();
        const int64_t len = static_cast<int64_t>(items.size());
        int64_t start, stop, step;
        if (!SliceIndices(len, slice, start, stop, step))
            return InternalValue();

        InternalValueList out;
        AppendSlicedRange(out, std::move(items), start, stop, step);
        return InternalValue(ListAdapter::CreateAdapter(std::move(out)));
    }

    template<typename CharT>
    InternalValue operator()(const std::basic_string<CharT>& str, const Slice& slice) const
    {
        const int64_t len = static_cast<int64_t>(str.size());
        int64_t start, stop, step;
        if (!SliceIndices(len, slice, start, stop, step))
            return InternalValue();

        std::basic_string<CharT> out;
        if (step > 0)
        {
            for (int64_t i = start; i < stop; i += step)
                out.push_back(str[static_cast<size_t>(i)]);
        }
        else
        {
            for (int64_t i = start; i > stop; i += step)
                out.push_back(str[static_cast<size_t>(i)]);
        }
        return TargetString(std::move(out));
    }

    // NOTE: non-template overloads are required here — a templated
    // basic_string_view<CharT> overload loses partial ordering against
    // BaseVisitor's (T&&, U&&) catch-all for class-type second arguments.
    // The delegated call must also pass an lvalue: an rvalue string binds
    // better to the catch-all's forwarding reference.
    InternalValue operator()(const nonstd::string_view& str, const Slice& slice) const
    {
        const std::string tmp(str.begin(), str.end());
        return (*this)(tmp, slice);
    }

    InternalValue operator()(const nonstd::wstring_view& str, const Slice& slice) const
    {
        const std::wstring tmp(str.begin(), str.end());
        return (*this)(tmp, slice);
    }

    template<typename CharT>
    InternalValue operator()(const KeyValuePair& values, const std::basic_string<CharT>& fieldName) const
    {
        return SubscriptKvPair(values, ConvertString<std::string>(fieldName));
    }

    template<typename CharT>
    InternalValue operator()(const KeyValuePair& values, const nonstd::basic_string_view<CharT>& fieldName) const
    {
        return SubscriptKvPair(values, ConvertString<std::string>(fieldName));
    }

    InternalValue SubscriptKvPair(const KeyValuePair& values, const std::string& field) const
    {
        // std::cout << "operator() (const KeyValuePair& values, const std::string& field)" << ": field = " << field << std::endl;
        if (field == "key")
            return InternalValue(values.key);
        else if (field == "value")
            return values.value;

        return InternalValue();
    }
};

InternalValue Subscript(const InternalValue& val, const InternalValue& subscript, RenderContext* values)
{
    // Subscripting an undefined value raises an error, matching upstream
    // Jinja2's UndefinedError on chained access (e.g. `printer.missing.f`).
    // A bare undefined value itself (e.g. `printer.missing is defined`)
    // never reaches this path and remains non-erroring.
    if (val.IsEmpty())
        throw std::runtime_error("'undefined' has no attribute or item");

    static const std::string callOperName = "value()";
    auto result = Apply2<SubscriptionVisitor>(val, subscript);

    if (!values)
        return result;

    auto map = GetIf<MapAdapter>(&result);
    if (!map || !map->HasValue(callOperName))
        return result;

    auto callableVal = map->GetValueByName(callOperName);
    auto callable = GetIf<Callable>(&callableVal);
    if (!callable || callable->GetKind() == Callable::Macro || callable->GetType() == Callable::Type::Statement)
        return result;

    CallParams callParams;
    return callable->GetExpressionCallable()(callParams, *values);
}

InternalValue Subscript(const InternalValue& val, const std::string& subscript, RenderContext* values)
{
    return Subscript(val, InternalValue(subscript), values);
}

struct StringGetter : public visitors::BaseVisitor<std::string>
{
    using BaseVisitor::operator();

    std::string operator()(const std::string& str) const { return str; }
    std::string operator()(const nonstd::string_view& str) const { return std::string(str.begin(), str.end()); }
    std::string operator()(const std::wstring& str) const { return ConvertString<std::string>(str); }
    std::string operator()(const nonstd::wstring_view& str) const { return ConvertString<std::string>(str); }
};

std::string AsString(const InternalValue& val)
{
    return Apply<StringGetter>(val);
}

struct ListConverter : public visitors::BaseVisitor<boost::optional<ListAdapter>>
{
    using BaseVisitor::operator();

    using result_t = boost::optional<ListAdapter>;

    bool strictConvertion;

    ListConverter(bool strict)
        : strictConvertion(strict)
    {
    }

    result_t operator()(const ListAdapter& list) const { return list; }
    result_t operator()(const MapAdapter& map) const
    {
        if (strictConvertion)
            return result_t();

        InternalValueList list;
        for (auto& k : map.GetKeys())
            list.push_back(TargetString(k));

        return ListAdapter::CreateAdapter(std::move(list));
    }

    template<typename CharT>
    result_t operator() (const std::basic_string<CharT>& str) const
    {
        return strictConvertion ? result_t() : result_t(ListAdapter::CreateAdapter(str.size(), [str](size_t idx) {
            return TargetString(str.substr(idx, 1));}));
    }

    template<typename CharT>
    result_t operator()(const nonstd::basic_string_view<CharT>& str) const
    {
        return strictConvertion ? result_t() : result_t(ListAdapter::CreateAdapter(str.size(), [str](size_t idx) {
            return TargetString(std::basic_string<CharT>(str[idx], 1)); }));
    }
};

ListAdapter ConvertToList(const InternalValue& val, bool& isConverted, bool strictConversion)
{
    auto result = Apply<ListConverter>(val, strictConversion);
    if (!result)
    {
        isConverted = false;
        return ListAdapter();
    }
    isConverted = true;
    return result.get();
}

ListAdapter ConvertToList(const InternalValue& val, InternalValue subscipt, bool& isConverted, bool strictConversion)
{
    auto result = Apply<ListConverter>(val, strictConversion);
    if (!result)
    {
        isConverted = false;
        return ListAdapter();
    }
    isConverted = true;

    if (IsEmpty(subscipt))
        return std::move(result.get());

    return result.get().ToSubscriptedList(subscipt, false);
}

template<typename T>
class ByRef
{
public:
    explicit ByRef(const T& val)
        : m_val(&val)
    {
    }

    const T& Get() const { return *m_val; }
    T& Get() { return *const_cast<T*>(m_val); }
    bool ShouldExtendLifetime() const { return false; }
    bool operator==(const ByRef<T>& other) const
    {
        if (m_val && other.m_val && m_val != other.m_val)
            return false;
        if ((m_val && !other.m_val) || (!m_val && other.m_val))
            return false;
        return true;
    }
    bool operator!=(const ByRef<T>& other) const
    {
        return !(*this == other);
    }
private:
    const T* m_val{};
};

template<typename T>
class ByVal
{
public:
    explicit ByVal(T&& val)
        : m_val(std::move(val))
    {
    }
    ~ByVal() = default;

    const T& Get() const { return m_val; }
    T& Get() { return m_val; }
    bool ShouldExtendLifetime() const { return false; }
    bool operator==(const ByVal<T>& other) const
    {
        return m_val == other.m_val;
    }
    bool operator!=(const ByVal<T>& other) const
    {
        return !(*this == other);
    }
private:
    T m_val;
};

template<typename T>
class BySharedVal
{
public:
    explicit BySharedVal(T&& val)
        : m_val(std::make_shared<T>(std::move(val)))
    {
    }
    ~BySharedVal() = default;

    const T& Get() const { return *m_val; }
    T& Get() { return *m_val; }
    bool ShouldExtendLifetime() const { return true; }

    bool operator==(const BySharedVal<T>& other) const
    {
        return m_val == other.m_val;
    }
    bool operator!=(const BySharedVal<T>& other) const
    {
        return !(*this == other);
    }
private:
    std::shared_ptr<T> m_val;
};

template<template<typename> class Holder>
class GenericListAdapter : public IListAccessor
{
public:
    struct Enumerator : public IListAccessorEnumerator
    {
        ListEnumeratorPtr m_enum;

        explicit Enumerator(ListEnumeratorPtr e)
            : m_enum(std::move(e))
        {
        }

        // Inherited via IListAccessorEnumerator
        void Reset() override
        {
            if (m_enum)
                m_enum->Reset();
        }
        bool MoveNext() override { return !m_enum ? false : m_enum->MoveNext(); }
        InternalValue GetCurrent() const override { return !m_enum ? InternalValue() : Value2IntValue(m_enum->GetCurrent()); }
        IListAccessorEnumerator* Clone() const override { return !m_enum ? new Enumerator(MakeEmptyListEnumeratorPtr()) : new Enumerator(m_enum->Clone()); }
        IListAccessorEnumerator* Transfer() override { return new Enumerator(std::move(m_enum)); }
        bool IsEqual(const IComparable& other) const override
        {
            auto* val = dynamic_cast<const Enumerator*>(&other);
            if (!val)
                return false;
            if (m_enum && val->m_enum && !m_enum->IsEqual(*val->m_enum))
                return false;
            if ((m_enum && !val->m_enum) || (!m_enum && val->m_enum))
                return false;
            return true;
        }
    };

    template<typename U>
    GenericListAdapter(U&& values)
        : m_values(std::forward<U>(values))
    {
    }

    nonstd::optional<size_t> GetSize() const override { return m_values.Get().GetSize(); }
    nonstd::optional<InternalValue> GetItem(int64_t idx) const override
    {
        const IListItemAccessor* accessor = m_values.Get().GetAccessor();
        auto indexer = accessor->GetIndexer();
        if (!indexer)
            return nonstd::optional<InternalValue>();

        auto val = indexer->GetItemByIndex(idx);
        return visit(visitors::InputValueConvertor(true, false), std::move(val.data())).get();
    }
    bool ShouldExtendLifetime() const override { return m_values.ShouldExtendLifetime(); }
    ListAccessorEnumeratorPtr CreateListAccessorEnumerator() const override
    {
        const IListItemAccessor* accessor = m_values.Get().GetAccessor();
        if (!accessor)
            return ListAccessorEnumeratorPtr(new Enumerator(MakeEmptyListEnumeratorPtr()));
        return ListAccessorEnumeratorPtr(new Enumerator(m_values.Get().GetAccessor()->CreateEnumerator()));
    }
    GenericList CreateGenericList() const override
    {
        // return m_values.Get();
        return GenericList([list = m_values]() -> const IListItemAccessor* { return list.Get().GetAccessor(); });
    }

private:
    Holder<GenericList> m_values;
};

template<template<typename> class Holder>
class ValuesListAdapter : public IndexedListAccessorImpl<ValuesListAdapter<Holder>>
{
public:
    template<typename U>
    ValuesListAdapter(U&& values)
        : m_values(std::forward<U>(values))
    {
    }

    size_t GetItemsCountImpl() const { return m_values.Get().size(); }
    nonstd::optional<InternalValue> GetItem(int64_t idx) const override
    {
        const auto& val = m_values.Get()[static_cast<size_t>(idx)];
        return visit(visitors::InputValueConvertor(false, true), val.data()).get();
    }
    bool ShouldExtendLifetime() const override { return m_values.ShouldExtendLifetime(); }
    GenericList CreateGenericList() const override
    {
        // return m_values.Get();
        return GenericList([list = *this]() -> const IListItemAccessor* { return &list; });
    }

private:
    Holder<ValuesList> m_values;
};

ListAdapter ListAdapter::CreateAdapter(InternalValueList&& values)
{
    class Adapter : public IndexedListAccessorImpl<Adapter>
    {
    public:
        explicit Adapter(InternalValueList&& values)
            : m_values(std::move(values))
        {
        }

        size_t GetItemsCountImpl() const { return m_values.size(); }
        nonstd::optional<InternalValue> GetItem(int64_t idx) const override { return m_values[static_cast<size_t>(idx)]; }
        bool ShouldExtendLifetime() const override { return false; }
        GenericList CreateGenericList() const override
        {
            return GenericList([adapter = *this]() -> const IListItemAccessor* { return &adapter; });
        }

    private:
        InternalValueList m_values;
    };

    return ListAdapter([accessor = Adapter(std::move(values))]() { return &accessor; });
}

ListAdapter ListAdapter::CreateAdapter(const GenericList& values)
{
    return ListAdapter([accessor = GenericListAdapter<ByRef>(values)]() { return &accessor; });
}

ListAdapter ListAdapter::CreateAdapter(const ValuesList& values)
{
    return ListAdapter([accessor = ValuesListAdapter<ByRef>(values)]() { return &accessor; });
}

ListAdapter ListAdapter::CreateAdapter(GenericList&& values)
{
    return ListAdapter([accessor = GenericListAdapter<BySharedVal>(std::move(values))]() { return &accessor; });
}

ListAdapter ListAdapter::CreateAdapter(ValuesList&& values)
{
    return ListAdapter([accessor = ValuesListAdapter<BySharedVal>(std::move(values))]() { return &accessor; });
}

ListAdapter ListAdapter::CreateAdapter(std::function<nonstd::optional<InternalValue>()> fn)
{
    using GenFn = std::function<nonstd::optional<InternalValue>()>;

    class Adapter : public IListAccessor
    {
    public:
        class Enumerator : public IListAccessorEnumerator
        {
        public:
            explicit Enumerator(const GenFn* fn)
                : m_fn(fn)
            {
                if (!fn)
                    throw std::runtime_error("List enumerator couldn't be created without element accessor function!");
            }

            void Reset() override {}

            bool MoveNext() override
            {
                if (m_isFinished)
                    return false;

                auto res = (*m_fn)();
                if (!res)
                    return false;

                m_current = *res;

                return true;
            }

            InternalValue GetCurrent() const override { return m_current; }

            IListAccessorEnumerator* Clone() const override
            {
                auto result = new Enumerator(*this);
                return result;
            }

            IListAccessorEnumerator* Transfer() override
            {
                auto result = new Enumerator(std::move(*this));
                return result;
            }

            bool IsEqual(const IComparable& other) const override
            {
                auto* val = dynamic_cast<const Enumerator*>(&other);
                if (!val)
                    return false;
                if (m_isFinished != val->m_isFinished)
                    return false;
                if (m_current != val->m_current)
                    return false;
                // TODO: compare fn?
                if (m_fn != val->m_fn)
                    return false;
                return true;
            }

        protected:
            const GenFn* m_fn{};
            InternalValue m_current;
            bool m_isFinished = false;
        };

        explicit Adapter(std::function<nonstd::optional<InternalValue>()>&& fn)
            : m_fn(std::move(fn))
        {
        }

        nonstd::optional<size_t> GetSize() const override { return nonstd::optional<size_t>(); }
        nonstd::optional<InternalValue> GetItem(int64_t /*idx*/) const override { return nonstd::optional<InternalValue>(); }
        bool ShouldExtendLifetime() const override { return false; }
        ListAccessorEnumeratorPtr CreateListAccessorEnumerator() const override { return ListAccessorEnumeratorPtr(new Enumerator(&m_fn)); }

        GenericList CreateGenericList() const override
        {
            return GenericList(); //  return GenericList([adapter = *this]() -> const ListItemAccessor* {return &adapter; });
        }

    private:
        std::function<nonstd::optional<InternalValue>()> m_fn;
    };

    return ListAdapter([accessor = Adapter(std::move(fn))]() { return &accessor; });
}

ListAdapter ListAdapter::CreateAdapter(size_t listSize, std::function<InternalValue(size_t idx)> fn)
{
    using GenFn = std::function<InternalValue(size_t idx)>;

    class Adapter : public IndexedListAccessorImpl<Adapter>
    {
    public:
        explicit Adapter(size_t listSize, GenFn&& fn)
            : m_listSize(listSize)
            , m_fn(std::move(fn))
        {
        }

        size_t GetItemsCountImpl() const { return m_listSize; }
        nonstd::optional<InternalValue> GetItem(int64_t idx) const override { return m_fn(static_cast<size_t>(idx)); }
        bool ShouldExtendLifetime() const override { return false; }
        GenericList CreateGenericList() const override
        {
            return GenericList([adapter = *this]() -> const IListItemAccessor* { return &adapter; });
        }

    private:
        size_t m_listSize;
        GenFn m_fn;
    };

    return ListAdapter([accessor = Adapter(listSize, std::move(fn))]() { return &accessor; });
}

template<typename Holder>
auto CreateIndexedSubscribedList(Holder&& holder, const InternalValue& subscript, size_t size)
{
    return ListAdapter::CreateAdapter(
      size, [h = std::forward<Holder>(holder), subscript](size_t idx) -> InternalValue { return Subscript(h.Get().GetValueByIndex(idx), subscript, nullptr); });
}

template<typename Holder>
auto CreateGenericSubscribedList(Holder&& holder, const InternalValue& subscript)
{
    return ListAdapter::CreateAdapter([h = std::forward<Holder>(holder), e = ListAccessorEnumeratorPtr(), isFirst = true, isLast = false, subscript]() mutable {
        using ResultType = nonstd::optional<InternalValue>;
        if (isFirst)
        {
            e = h.Get().GetEnumerator();
            isLast = !e->MoveNext();
            isFirst = false;
        }
        if (isLast)
            return ResultType();

        return ResultType(Subscript(e->GetCurrent(), subscript, nullptr));
    });
}

ListAdapter ListAdapter::ToSubscriptedList(const InternalValue& subscript, bool asRef) const
{
    auto listSize = GetSize();
    if (asRef)
    {
        ByRef<ListAdapter> holder(*this);
        return listSize ? CreateIndexedSubscribedList(holder, subscript, *listSize) : CreateGenericSubscribedList(holder, subscript);
    }
    else
    {
        ListAdapter tmp(*this);
        BySharedVal<ListAdapter> holder(std::move(tmp));
        return listSize ? CreateIndexedSubscribedList(std::move(holder), subscript, *listSize) : CreateGenericSubscribedList(std::move(holder), subscript);
    }
}

InternalValueList ListAdapter::ToValueList() const
{
    InternalValueList result;
    std::copy(begin(), end(), std::back_inserter(result));
    return result;
}

template<template<typename> class Holder, bool CanModify>
class InternalValueMapAdapter : public MapAccessorImpl<InternalValueMapAdapter<Holder, CanModify>>
{
public:
    template<typename U>
    InternalValueMapAdapter(U&& values)
        : m_values(std::forward<U>(values))
    {
    }

    size_t GetSize() const override { return m_values.Get().size(); }
    bool HasValue(const std::string& name) const override { return m_values.Get().count(name) != 0; }
    InternalValue GetItem(const std::string& name) const override
    {
        auto& vals = m_values.Get();
        auto p = vals.find(name);
        if (p == vals.end())
            return InternalValue();

        return p->second;
    }
    std::vector<std::string> GetKeys() const override
    {
        std::vector<std::string> result;

        for (auto& i : m_values.Get())
            result.push_back(i.first);

        return result;
    }

    bool SetValue(std::string name, const InternalValue& val) override
    {
        if (CanModify)
        {
            m_values.Get()[name] = val;
            return true;
        }
        return false;
    }
    bool ShouldExtendLifetime() const override { return m_values.ShouldExtendLifetime(); }
    GenericMap CreateGenericMap() const override
    {
        return GenericMap([accessor = *this]() -> const IMapItemAccessor* { return &accessor; });
    }
    bool IsEqual(const IComparable& other) const override
    {
        auto* val = dynamic_cast<const InternalValueMapAdapter*>(&other);
        if (!val)
            return false;
        return m_values == val->m_values;
    }
private:
    Holder<InternalValueMap> m_values;
};

InternalValue Value2IntValue(const Value& val)
{
    auto result = nonstd::visit(visitors::InputValueConvertor(false, true), val.data());
    if (result)
        return result.get();

    return InternalValue(ValueRef(val));
}

InternalValue Value2IntValue(Value&& val)
{
    auto result = nonstd::visit(visitors::InputValueConvertor(true, false), val.data());
    if (result)
        return result.get();

    return InternalValue(ValueRef(val));
}

template<template<typename> class Holder>
class GenericMapAdapter : public MapAccessorImpl<GenericMapAdapter<Holder>>
{
public:
    template<typename U>
    GenericMapAdapter(U&& values)
        : m_values(std::forward<U>(values))
    {
    }

    size_t GetSize() const override { return m_values.Get().GetSize(); }
    bool HasValue(const std::string& name) const override { return m_values.Get().HasValue(name); }
    InternalValue GetItem(const std::string& name) const override
    {
        auto val = m_values.Get().GetValueByName(name);
        if (val.isEmpty())
            return InternalValue();

        return Value2IntValue(std::move(val));
    }
    std::vector<std::string> GetKeys() const override { return m_values.Get().GetKeys(); }
    bool ShouldExtendLifetime() const override { return m_values.ShouldExtendLifetime(); }
    GenericMap CreateGenericMap() const override
    {
        return GenericMap([accessor = *this]() -> const IMapItemAccessor* { return accessor.m_values.Get().GetAccessor(); });
    }
    bool IsEqual(const IComparable& other) const override
    {
        auto* val = dynamic_cast<const GenericMapAdapter*>(&other);
        if (!val)
            return false;
        return m_values == val->m_values;
    }
private:
    Holder<GenericMap> m_values;
};

template<template<typename> class Holder>
class ValuesMapAdapter : public MapAccessorImpl<ValuesMapAdapter<Holder>>
{
public:
    template<typename U>
    ValuesMapAdapter(U&& values)
        : m_values(std::forward<U>(values))
    {
    }

    size_t GetSize() const override { return m_values.Get().size(); }
    bool HasValue(const std::string& name) const override { return m_values.Get().count(name) != 0; }
    InternalValue GetItem(const std::string& name) const override
    {
        auto& vals = m_values.Get();
        auto p = vals.find(name);
        if (p == vals.end())
            return InternalValue();

        return Value2IntValue(p->second);
    }
    std::vector<std::string> GetKeys() const override
    {
        std::vector<std::string> result;

        for (auto& i : m_values.Get())
            result.push_back(i.first);

        return result;
    }
    bool ShouldExtendLifetime() const override { return m_values.ShouldExtendLifetime(); }
    GenericMap CreateGenericMap() const override
    {
        return GenericMap([accessor = *this]() -> const IMapItemAccessor* { return &accessor; });
    }
    bool IsEqual(const IComparable& other) const override
    {
        auto* val = dynamic_cast<const ValuesMapAdapter*>(&other);
        if (!val)
            return false;
        return m_values == val->m_values;
    }
private:
    Holder<ValuesMap> m_values;
};

MapAdapter CreateMapAdapter(InternalValueMap&& values)
{
    return MapAdapter([accessor = InternalValueMapAdapter<ByVal, true>(std::move(values))]() mutable { return &accessor; });
}

MapAdapter CreateMapAdapter(const InternalValueMap* values)
{
    return MapAdapter([accessor = InternalValueMapAdapter<ByRef, false>(*values)]() mutable { return &accessor; });
}

MapAdapter CreateMapAdapter(const GenericMap& values)
{
    return MapAdapter([accessor = GenericMapAdapter<ByRef>(values)]() mutable { return &accessor; });
}

MapAdapter CreateMapAdapter(GenericMap&& values)
{
    return MapAdapter([accessor = GenericMapAdapter<BySharedVal>(std::move(values))]() mutable { return &accessor; });
}

MapAdapter CreateMapAdapter(const ValuesMap& values)
{
    return MapAdapter([accessor = ValuesMapAdapter<ByRef>(values)]() mutable { return &accessor; });
}

MapAdapter CreateMapAdapter(ValuesMap&& values)
{
    return MapAdapter([accessor = ValuesMapAdapter<BySharedVal>(std::move(values))]() mutable { return &accessor; });
}

struct OutputValueConvertor
{
    using result_t = Value;

    result_t operator()(const EmptyValue&) const { return result_t(); }
    result_t operator()(const MapAdapter& adapter) const { return result_t(adapter.CreateGenericMap()); }
    result_t operator()(const ListAdapter& adapter) const { return result_t(adapter.CreateGenericList()); }
    result_t operator()(const ValueRef& ref) const { return ref.get(); }
    result_t operator()(const TargetString& str) const
    {
        switch (str.index())
        {
            case 0:
                return nonstd::get<std::string>(str);
            default:
                return nonstd::get<std::wstring>(str);
        }
    }
    result_t operator()(const TargetStringView& str) const
    {
        switch (str.index())
        {
            case 0:
                return nonstd::get<nonstd::string_view>(str);
            default:
                return nonstd::get<nonstd::wstring_view>(str);
        }
    }
    result_t operator()(const KeyValuePair& pair) const { return ValuesMap{ { "key", Value(pair.key) }, { "value", IntValue2Value(pair.value) } }; }
    result_t operator()(const Callable&) const { return result_t(); }
    result_t operator()(const UserCallable&) const { return result_t(); }
    result_t operator()(const std::shared_ptr<IRendererBase>&) const { return result_t(); }
    result_t operator()(const Slice&) const { return result_t(); }

    template<typename T>
    result_t operator()(const RecWrapper<T>& val) const
    {
        return this->operator()(const_cast<const T&>(*val));
    }

    template<typename T>
    result_t operator()(RecWrapper<T>& val) const
    {
        return this->operator()(*val);
    }

    template<typename T>
    result_t operator()(T&& val) const
    {
        return result_t(std::forward<T>(val));
    }

    bool m_byValue;
};

Value OptIntValue2Value(nonstd::optional<InternalValue> val)
{
    if (val)
        return Apply<OutputValueConvertor>(val.value());

    return Value();
}

Value IntValue2Value(const InternalValue& val)
{
    return Apply<OutputValueConvertor>(val);
}

class ContextMapper : public IMapItemAccessor
{
public:
    explicit ContextMapper(RenderContext* context)
        : m_context(context)
    {
    }

    size_t GetSize() const override { return std::numeric_limits<size_t>::max(); }
    bool HasValue(const std::string& name) const override
    {
        bool found = false;
        m_context->FindValue(name, found);
        return found;
    }
    Value GetValueByName(const std::string& name) const override
    {
        bool found = false;
        auto p = m_context->FindValue(name, found);
        return found ? IntValue2Value(p->second) : Value();
    }
    std::vector<std::string> GetKeys() const override { return std::vector<std::string>(); }

    bool IsEqual(const IComparable& other) const override
    {
        auto* val = dynamic_cast<const ContextMapper*>(&other);
        if (!val)
            return false;
        if (m_context && val->m_context && !m_context->IsEqual(*val->m_context))
        {
            return false;
        }
        if ((m_context && !val->m_context) || (!m_context && val->m_context))
            return false;
        return true;
    }

private:
    RenderContext* m_context;
};

UserCallableParams PrepareUserCallableParams(const CallParams& params, RenderContext& context, const std::vector<ArgumentInfo>& argsInfo)
{
    UserCallableParams result;

    ParsedArguments args = helpers::ParseCallParams(argsInfo, params, result.paramsParsed);
    if (!result.paramsParsed)
        return result;

    for (auto& argInfo : argsInfo)
    {
        if (argInfo.name.size() > 1 && argInfo.name[0] == '*')
            continue;

        auto p = args.args.find(argInfo.name);
        if (p == args.args.end())
        {
            result.args[argInfo.name] = IntValue2Value(argInfo.defaultVal);
            continue;
        }

        const auto& v = p->second;
        result.args[argInfo.name] = IntValue2Value(v);
    }

    ValuesMap extraKwArgs;
    for (auto& p : args.extraKwArgs)
        extraKwArgs[p.first] = IntValue2Value(p.second);
    result.extraKwArgs = Value(std::move(extraKwArgs));

    ValuesList extraPosArgs;
    for (auto& p : args.extraPosArgs)
        extraPosArgs.push_back(IntValue2Value(p));
    result.extraPosArgs = Value(std::move(extraPosArgs));
    result.context = GenericMap([accessor = ContextMapper(&context)]() -> const IMapItemAccessor* { return &accessor; });

    return result;
}

namespace visitors
{

InputValueConvertor::result_t InputValueConvertor::ConvertUserCallable(const UserCallable& val)
{
    std::vector<ArgumentInfo> args;
    for (auto& pi : val.argsInfo)
    {
        args.emplace_back(pi.paramName, pi.isMandatory, Value2IntValue(pi.defValue));
    }

    return InternalValue(Callable(Callable::UserCallable, [val, argsInfo = std::move(args)](const CallParams& params, RenderContext& context) -> InternalValue {
        auto ucParams = PrepareUserCallableParams(params, context, argsInfo);
        return Value2IntValue(val.callable(ucParams));
    }));
}

} // namespace visitors

} // namespace jinja2
