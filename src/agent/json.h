#pragma once
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace cameravfx {

class Json {
public:
    enum class Type { Null, Bool, Number, String, Array, Object };

    static std::optional<Json> Parse(std::string_view text);

    Type Kind() const { return type_; }
    bool IsNull() const { return type_ == Type::Null; }
    const Json& operator[](std::string_view key) const;
    const std::vector<Json>& Items() const { return items_; }
    const std::string& Str() const { return string_; }
    double Num(double fallback = 0) const { return type_ == Type::Number ? number_ : fallback; }
    bool Bool(bool fallback = false) const { return type_ == Type::Bool ? bool_ : fallback; }

private:
    friend class JsonParser;
    Type type_ = Type::Null;
    bool bool_ = false;
    double number_ = 0;
    std::string string_;
    std::vector<Json> items_;
    std::vector<std::pair<std::string, Json>> members_;
};

std::string JsonQuote(std::string_view utf8);

}
