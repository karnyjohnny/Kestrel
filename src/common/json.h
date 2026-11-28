// Minimalny parser JSON (bez zaleznosci). Potrzebny do handoffu i mostu
// JSON-liniowego z launcherem. Nie obsluguje duplikatow kluczy w sensie
// specyfikacji - zwraca pierwszy, co jest wystarczajace dla naszych plikow.
#pragma once

#include <cstddef>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace kobuz::json {

class Reader;  // parser zdefiniowany w json.cpp

class Value {
public:
    enum class Type { Null, Bool, Number, String, Array, Object };

    Type type() const noexcept { return type_; }
    bool is_null() const noexcept { return type_ == Type::Null; }
    bool is_object() const noexcept { return type_ == Type::Object; }
    bool is_array() const noexcept { return type_ == Type::Array; }

    bool boolean(bool fallback = false) const noexcept {
        return type_ == Type::Bool ? bool_ : fallback;
    }
    double number(double fallback = 0.0) const noexcept {
        return type_ == Type::Number ? number_ : fallback;
    }
    long long integer(long long fallback = 0) const noexcept {
        return type_ == Type::Number ? static_cast<long long>(number_) : fallback;
    }
    std::string_view text() const noexcept {
        return type_ == Type::String ? std::string_view(text_) : std::string_view{};
    }
    const std::vector<Value>& items() const noexcept { return array_; }
    const std::vector<std::pair<std::string, Value>>& members() const noexcept { return object_; }

    const Value* find(std::string_view key) const noexcept {
        for (const auto& [name, value] : object_) {
            if (name == key) return &value;
        }
        return nullptr;
    }

private:
    Type type_ = Type::Null;
    bool bool_ = false;
    double number_ = 0.0;
    std::string text_;
    std::vector<Value> array_;
    std::vector<std::pair<std::string, Value>> object_;

    friend class Reader;
    friend std::optional<Value> parse(std::string_view input, std::string& error);
};

// Parse caly tekst. Bledy opisane po polsku, z pozycja w znakach.
std::optional<Value> parse(std::string_view input, std::string& error);

// Parse jeden dokument na poczatku bufora i zwraca liczbe zuzytych znakow.
// Pozwala czytac pliki z kilkoma obiektami JSON (handoff z roznej postaci).
std::optional<Value> parse_one(std::string_view input, std::size_t& consumed,
                               std::string& error);

}  // namespace kobuz::json
