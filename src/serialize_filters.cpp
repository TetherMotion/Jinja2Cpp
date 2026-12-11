#include "filters.h"
#include "generic_adapters.h"
#include "out_stream.h"
#include "testers.h"
#include "value_helpers.h"
#include "value_visitors.h"

#include <fmt/args.h>

#include <algorithm>
#include <cctype>
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <numeric>
#include <random>
#include <sstream>
#include <string>
#include <unordered_map>
#include <vector>

#ifdef JINJA2CPP_WITH_JSON_BINDINGS_BOOST
#include "binding/boost_json_serializer.h"
using DocumentWrapper = jinja2::boost_json_serializer::DocumentWrapper;
#else
#include "binding/rapid_json_serializer.h"
using DocumentWrapper = jinja2::rapidjson_serializer::DocumentWrapper;
#endif


using namespace std::string_literals;

namespace jinja2
{
namespace filters
{
struct PrettyPrinter : visitors::BaseVisitor<std::string>
{
    using BaseVisitor::operator();

    PrettyPrinter(const RenderContext* context)
        : m_context(context)
    {
    }

    std::string operator()(const ListAdapter& list) const
    {
        std::string str;
        auto os = std::back_inserter(str);

        fmt::format_to(os, "[");
        bool isFirst = true;

        for (auto& v : list)
        {
            if (isFirst)
                isFirst = false;
            else
                fmt::format_to(os, ", ");
            fmt::format_to(os, "{}", Apply<PrettyPrinter>(v, m_context));
        }
        fmt::format_to(os, "]");

        return str;
    }

    std::string operator()(const MapAdapter& map) const
    {
        std::string str;
        auto os = std::back_inserter(str);

        fmt::format_to(os, "{{");

        const auto& keys = map.GetKeys();

        bool isFirst = true;
        for (auto& k : keys)
        {
            if (isFirst)
                isFirst = false;
            else
                fmt::format_to(os, ", ");

            fmt::format_to(os, "'{}': ", k);
            fmt::format_to(os, "{}", Apply<PrettyPrinter>(map.GetValueByName(k), m_context));
        }

        fmt::format_to(os, "}}");

        return str;
    }

    std::string operator()(const KeyValuePair& kwPair) const
    {
        std::string str;
        auto os = std::back_inserter(str);

        fmt::format_to(os, "'{}': ", kwPair.key);
        fmt::format_to(os, "{}", Apply<PrettyPrinter>(kwPair.value, m_context));

        return str;
    }

    std::string operator()(const std::string& str) const { return fmt::format("'{}'", str); }

    std::string operator()(const nonstd::string_view& str) const { return fmt::format("'{}'", fmt::basic_string_view<char>(str.data(), str.size())); }

    std::string operator()(const std::wstring& str) const { return fmt::format("'{}'", ConvertString<std::string>(str)); }

    std::string operator()(const nonstd::wstring_view& str) const { return fmt::format("'{}'", ConvertString<std::string>(str)); }

    std::string operator()(bool val) const { return val ? "true"s : "false"s; }

    std::string operator()(EmptyValue) const { return "none"s; }

    std::string operator()(const Callable&) const { return "<callable>"s; }

    std::string operator()(double val) const
    {
        std::string str;
        auto os = std::back_inserter(str);

        fmt::format_to(os, "{:.8g}", val);

        return str;
    }

    std::string operator()(int64_t val) const { return fmt::format("{}", val); }

    const RenderContext* m_context;
};

PrettyPrint::PrettyPrint(FilterParams params) {}

InternalValue PrettyPrint::Filter(const InternalValue& baseVal, RenderContext& context)
{
    return Apply<PrettyPrinter>(baseVal, &context);
}

Serialize::Serialize(const FilterParams params, const Serialize::Mode mode)
    : m_mode(mode)
{
    switch (mode)
    {
        case JsonMode:
            ParseParams({ { "indent", false, static_cast<int64_t>(0) } }, params);
            break;
        default:
            break;
    }
}

InternalValue Serialize::Filter(const InternalValue& value, RenderContext& context)
{
    if (m_mode == JsonMode)
    {
        const auto indent = ConvertToInt(this->GetArgumentValue("indent", context));
        DocumentWrapper jsonDoc;
        const auto jsonValue = jsonDoc.CreateValue(value);
        const auto jsonString = jsonValue.AsString(static_cast<uint8_t>(indent));
        const auto result = std::accumulate(jsonString.begin(), jsonString.end(), ""s, [](const auto &str, const auto &c)
        {
            switch (c)
            {
            case '<':
                return str + "\\u003c";
                break;
            case '>':
                return str +"\\u003e";
                break;
            case '&':
                return str +"\\u0026";
                break;
            case '\'':
                return str +"\\u0027";
                break;
            default:
                return str + c;
                break;
            }
        });

        return result;
    }

    return InternalValue();
}

namespace
{

// Python str() for printf '%s' arguments: strings pass through raw,
// bool -> 'True'/'False', None -> 'None', containers via repr().
struct PyFormatStrVisitor : visitors::BaseVisitor<std::string>
{
    using BaseVisitor::operator();

    template<typename CharT>
    std::string operator()(const std::basic_string<CharT>& str) const
    {
        return ConvertString<std::string>(std::basic_string<CharT>(str));
    }

    template<typename CharT>
    std::string operator()(const nonstd::basic_string_view<CharT>& str) const
    {
        return ConvertString<std::string>(std::basic_string<CharT>(str.begin(), str.end()));
    }

    std::string operator()(bool val) const { return val ? "True"s : "False"s; }

    std::string operator()(int64_t val) const { return std::to_string(val); }

    std::string operator()(double val) const { return visitors::PythonFloatRepr(val); }

    std::string operator()(const NoneValue&) const { return "None"s; }

    std::string operator()(const EmptyValue&) const { return ""s; }

    template<typename T>
    std::string operator()(const T& val) const
    {
        std::string out;
        visitors::PyReprVisitor pv(&out);
        pv(val);
        return out;
    }
};

// Python int() truncation semantics for printf '%d' & friends.
struct PyFormatIntVisitor : visitors::BaseVisitor<long long>
{
    using BaseVisitor::operator();

    long long operator()(bool val) const { return val ? 1 : 0; }
    long long operator()(int64_t val) const { return static_cast<long long>(val); }
    long long operator()(double val) const { return static_cast<long long>(val); }

    template<typename CharT>
    long long operator()(const std::basic_string<CharT>& str) const
    {
        auto s = ConvertString<std::string>(std::basic_string<CharT>(str));
        return PyParseInt(s);
    }

    template<typename CharT>
    long long operator()(const nonstd::basic_string_view<CharT>& str) const
    {
        auto s = ConvertString<std::string>(std::basic_string<CharT>(str.begin(), str.end()));
        return PyParseInt(s);
    }

    template<typename T>
    long long operator()(const T&) const { return 0; }

    static long long PyParseInt(const std::string& s)
    {
        size_t b = 0, e = s.size();
        while (b < e && std::isspace(static_cast<unsigned char>(s[b]))) ++b;
        while (e > b && std::isspace(static_cast<unsigned char>(s[e - 1]))) --e;
        if (b == e)
            return 0;
        // Python int() accepts an optional sign and 0x/0o/0b prefixes.
        int base = 10;
        size_t p = b;
        bool neg = false;
        if (s[p] == '+' || s[p] == '-') { neg = s[p] == '-'; ++p; }
        if (p + 1 < e && s[p] == '0' && (s[p + 1] == 'x' || s[p + 1] == 'X')) { base = 16; p += 2; }
        else if (p + 1 < e && s[p] == '0' && (s[p + 1] == 'o' || s[p + 1] == 'O')) { base = 8; p += 2; }
        else if (p + 1 < e && s[p] == '0' && (s[p + 1] == 'b' || s[p + 1] == 'B')) { base = 2; p += 2; }
        char* end = nullptr;
        errno = 0;
        long long v = std::strtoll(s.c_str() + p, &end, base);
        if (end == s.c_str() + p)
            return 0;
        return neg ? -v : v;
    }
};

// Python float() semantics for printf '%f' & friends.
struct PyFormatDoubleVisitor : visitors::BaseVisitor<double>
{
    using BaseVisitor::operator();

    double operator()(bool val) const { return val ? 1.0 : 0.0; }
    double operator()(int64_t val) const { return static_cast<double>(val); }
    double operator()(double val) const { return val; }

    template<typename CharT>
    double operator()(const std::basic_string<CharT>& str) const
    {
        auto s = ConvertString<std::string>(std::basic_string<CharT>(str));
        return PyParseDouble(s);
    }

    template<typename CharT>
    double operator()(const nonstd::basic_string_view<CharT>& str) const
    {
        auto s = ConvertString<std::string>(std::basic_string<CharT>(str.begin(), str.end()));
        return PyParseDouble(s);
    }

    template<typename T>
    double operator()(const T&) const { return 0.0; }

    static double PyParseDouble(const std::string& s)
    {
        size_t b = 0, e = s.size();
        while (b < e && std::isspace(static_cast<unsigned char>(s[b]))) ++b;
        while (e > b && std::isspace(static_cast<unsigned char>(s[e - 1]))) --e;
        if (b == e)
            return 0.0;
        char* end = nullptr;
        double v = std::strtod(s.c_str() + b, &end);
        return end == s.c_str() + b ? 0.0 : v;
    }
};

struct PyFormatCharVisitor : visitors::BaseVisitor<int>
{
    using BaseVisitor::operator();

    int operator()(bool val) const { return val ? 1 : 0; }
    int operator()(int64_t val) const { return static_cast<int>(val & 0xff); }
    int operator()(double val) const { return static_cast<int>(static_cast<long long>(val) & 0xff); }

    template<typename CharT>
    int operator()(const std::basic_string<CharT>& str) const
    {
        return str.empty() ? 0 : static_cast<unsigned char>(str.front());
    }

    template<typename CharT>
    int operator()(const nonstd::basic_string_view<CharT>& str) const
    {
        return str.empty() ? 0 : static_cast<unsigned char>(str.front());
    }

    template<typename T>
    int operator()(const T&) const { return 0; }
};

template<typename... Args>
std::string PyFormatOne(const std::string& spec, Args... args)
{
    int need = std::snprintf(nullptr, 0, spec.c_str(), args...);
    if (need <= 0)
        return {};
    std::string out(static_cast<size_t>(need), '\0');
    std::snprintf(out.data(), out.size() + 1, spec.c_str(), args...);
    return out;
}

} // namespace

InternalValue StringFormat::Filter(const InternalValue& baseVal, RenderContext& context)
{
    // Jinja2's format filter is printf-style ('%s', '%d', '%(name)s',
    // '%%'), not str.format-style.
    const std::string fmt = AsString(baseVal);
    if (fmt.find('%') == std::string::npos)
        return InternalValue(fmt);

    std::vector<InternalValue> posArgs;
    posArgs.reserve(m_params.posParams.size());
    for (auto& p : m_params.posParams)
        posArgs.push_back(p->Evaluate(context));

    std::unordered_map<std::string, InternalValue> kwArgs;
    for (auto& kv : m_params.kwParams)
        kwArgs[kv.first] = kv.second->Evaluate(context);

    std::string result;
    result.reserve(fmt.size() + 16);
    size_t argi = 0;
    const size_t n = fmt.size();

    for (size_t i = 0; i < n; ++i)
    {
        if (fmt[i] != '%')
        {
            result.push_back(fmt[i]);
            continue;
        }
        if (i + 1 < n && fmt[i + 1] == '%')
        {
            result.push_back('%');
            ++i;
            continue;
        }

        size_t j = i + 1;
        std::string name;
        bool named = false;
        if (j < n && fmt[j] == '(')
        {
            auto close = fmt.find(')', j + 1);
            if (close == std::string::npos)
            {
                result.append(fmt, i, n - i);
                break;
            }
            name = fmt.substr(j + 1, close - j - 1);
            j = close + 1;
            named = true;
        }

        const size_t coreBegin = j;
        while (j < n && std::strchr("-+ #0", fmt[j]) != nullptr) ++j;
        while (j < n && std::isdigit(static_cast<unsigned char>(fmt[j]))) ++j;
        if (j < n && fmt[j] == '*')
        {
            // '*' width consumes an int arg in C printf; unsupported —
            // emit literally.
            result.push_back('%');
            continue;
        }
        if (j < n && fmt[j] == '.')
        {
            ++j;
            while (j < n && std::isdigit(static_cast<unsigned char>(fmt[j]))) ++j;
        }
        const size_t coreEnd = j;
        while (j < n && std::strchr("hljztL", fmt[j]) != nullptr) ++j;
        if (j >= n)
        {
            result.append(fmt, i, n - i);
            break;
        }
        const char conv = fmt[j];
        if (std::strchr("diouxXeEfFgGaAcsp", conv) == nullptr)
        {
            result.push_back('%');
            continue;
        }

        InternalValue arg;
        if (named)
        {
            auto it = kwArgs.find(name);
            if (it != kwArgs.end())
                arg = it->second;
        }
        else if (argi < posArgs.size())
        {
            arg = posArgs[argi++];
        }

        const std::string core = fmt.substr(coreBegin, coreEnd - coreBegin);
        switch (conv)
        {
        case 's':
        {
            auto s = Apply<PyFormatStrVisitor>(arg);
            result += PyFormatOne("%" + core + "s", s.c_str());
            break;
        }
        case 'd': case 'i': case 'o': case 'u': case 'x': case 'X':
        {
            auto v = Apply<PyFormatIntVisitor>(arg);
            result += PyFormatOne("%" + core + "ll" + std::string(1, conv), v);
            break;
        }
        case 'f': case 'F': case 'e': case 'E': case 'g': case 'G': case 'a': case 'A':
        {
            auto v = Apply<PyFormatDoubleVisitor>(arg);
            result += PyFormatOne("%" + core + std::string(1, conv), v);
            break;
        }
        case 'c':
        {
            auto v = Apply<PyFormatCharVisitor>(arg);
            result += PyFormatOne("%" + core + "c", v);
            break;
        }
        case 'p':
        {
            auto s = Apply<PyFormatStrVisitor>(arg);
            result += PyFormatOne("%" + core + "s", s.c_str());
            break;
        }
        default:
            break;
        }
        i = j;
    }

    return InternalValue(result);
}

class XmlAttrPrinter : public visitors::BaseVisitor<std::string>
{
public:
    using BaseVisitor::operator();

    explicit XmlAttrPrinter(RenderContext* context, bool isFirstLevel = false)
        : m_context(context)
        , m_isFirstLevel(isFirstLevel)
    {
    }

    std::string operator()(const ListAdapter& list) const
    {
        EnforceThatNested();

        return EscapeHtml(Apply<PrettyPrinter>(list, m_context));
    }

    std::string operator()(const MapAdapter& map) const
    {
        if (!m_isFirstLevel)
        {
            return EscapeHtml(Apply<PrettyPrinter>(map, m_context));
        }

        std::string str;
        auto os = std::back_inserter(str);

        const auto& keys = map.GetKeys();

        bool isFirst = true;
        for (auto& k : keys)
        {
            const auto& v = map.GetValueByName(k);
            const auto item = Apply<XmlAttrPrinter>(v, m_context, false);
            if (item.length() > 0)
            {
                if (isFirst)
                    isFirst = false;
                else
                    fmt::format_to(os, " ");

                fmt::format_to(os, "{}=\"{}\"", k, item);
            }
        }

        return str;
    }

    std::string operator()(const KeyValuePair& kwPair) const
    {
        EnforceThatNested();

        return EscapeHtml(Apply<PrettyPrinter>(kwPair, m_context));
    }

    std::string operator()(const std::string& str) const
    {
        EnforceThatNested();

        return EscapeHtml(str);
    }

    std::string operator()(const nonstd::string_view& str) const
    {
        EnforceThatNested();

        const auto result = fmt::format("{}", fmt::basic_string_view<char>(str.data(), str.size()));
        return EscapeHtml(result);
    }

    std::string operator()(const std::wstring& str) const
    {
        EnforceThatNested();

        return EscapeHtml(ConvertString<std::string>(str));
    }

    std::string operator()(const nonstd::wstring_view& str) const
    {
        EnforceThatNested();

        const auto result = fmt::format("{}", ConvertString<std::string>(str));
        return EscapeHtml(result);
    }

    std::string operator()(bool val) const
    {
        EnforceThatNested();

        return val ? "true"s : "false"s;
    }

    std::string operator()(EmptyValue) const
    {
        EnforceThatNested();

        return ""s;
    }

    std::string operator()(const Callable&) const
    {
        EnforceThatNested();

        return ""s;
    }

    std::string operator()(double val) const
    {
        EnforceThatNested();

        std::string str;
        auto os = std::back_inserter(str);

        fmt::format_to(os, "{:.8g}", val);

        return str;
    }

    std::string operator()(int64_t val) const
    {
        EnforceThatNested();

        return fmt::format("{}", val);
    }

private:
    void EnforceThatNested() const
    {
        if (m_isFirstLevel)
            m_context->GetRendererCallback()->ThrowRuntimeError(ErrorCode::InvalidValueType, ValuesList{});
    }

    std::string EscapeHtml(const std::string &str) const
    {
        const auto result = std::accumulate(str.begin(), str.end(), ""s, [](const auto &str, const auto &c)
        {
            switch (c)
            {
            case '<':
                return str + "&lt;";
                break;
            case '>':
                return str +"&gt;";
                break;
            case '&':
                return str +"&amp;";
                break;
            case '\'':
                return str +"&#39;";
                break;
            case '\"':
                return str +"&#34;";
                break;
            default:
                return str + c;
                break;
            }
        });

        return result;
    }

private:
    RenderContext* m_context;
    bool m_isFirstLevel;
};

XmlAttrFilter::XmlAttrFilter(FilterParams) {}

InternalValue XmlAttrFilter::Filter(const InternalValue& baseVal, RenderContext& context)
{
    return Apply<XmlAttrPrinter>(baseVal, &context, true);
}

} // namespace filters
} // namespace jinja2
