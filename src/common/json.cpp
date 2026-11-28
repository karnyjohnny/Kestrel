#include "common/json.h"

#include <cmath>
#include <cstdlib>

namespace kobuz::json {

class Reader {
public:
    explicit Reader(std::string_view text) : text_(text) {}

    std::optional<Value> one(std::string& error) {
        skip_ws();
        auto value = value_(0, error);
        if (value) consumed_ = pos_;
        return value;
    }

    std::size_t consumed_ = 0;

    std::optional<Value> document(std::string& error) {
        auto value = one(error);
        if (!value) return std::nullopt;
        skip_ws();
        if (pos_ != text_.size()) {
            error = "smieci po dokumencie JSON, pozycja " + std::to_string(pos_);
            return std::nullopt;
        }
        return value;
    }

private:
    std::string_view text_;
    std::size_t pos_ = 0;

    void skip_ws() noexcept {
        while (pos_ < text_.size()) {
            const char c = text_[pos_];
            if (c == ' ' || c == '\t' || c == '\n' || c == '\r') {
                ++pos_;
            } else {
                break;
            }
        }
    }

    bool consume(char expected) noexcept {
        skip_ws();
        if (pos_ < text_.size() && text_[pos_] == expected) {
            ++pos_;
            return true;
        }
        return false;
    }

    void fail(std::string& error, std::string_view what) const {
        error = std::string(what) + ", pozycja " + std::to_string(pos_);
    }

    static void append_utf8(std::string& out, unsigned codepoint) {
        if (codepoint < 0x80) {
            out.push_back(static_cast<char>(codepoint));
        } else if (codepoint < 0x800) {
            out.push_back(static_cast<char>(0xc0 | (codepoint >> 6)));
            out.push_back(static_cast<char>(0x80 | (codepoint & 0x3f)));
        } else {
            out.push_back(static_cast<char>(0xe0 | (codepoint >> 12)));
            out.push_back(static_cast<char>(0x80 | ((codepoint >> 6) & 0x3f)));
            out.push_back(static_cast<char>(0x80 | (codepoint & 0x3f)));
        }
    }

    std::optional<unsigned> hex4(std::string& error) {
        if (pos_ + 4 > text_.size()) {
            fail(error, "za krotki escape \\u");
            return std::nullopt;
        }
        unsigned value = 0;
        for (int i = 0; i < 4; ++i) {
            const char c = text_[pos_++];
            unsigned n = 0;
            if (c >= '0' && c <= '9') n = static_cast<unsigned>(c - '0');
            else if (c >= 'a' && c <= 'f') n = static_cast<unsigned>(c - 'a' + 10);
            else if (c >= 'A' && c <= 'F') n = static_cast<unsigned>(c - 'A' + 10);
            else {
                fail(error, "zly znak w escape \\u");
                return std::nullopt;
            }
            value = (value << 4) | n;
        }
        return value;
    }

    std::optional<std::string> string_(std::string& error) {
        if (!consume('"')) {
            fail(error, "oczekiwano cudzyslowu");
            return std::nullopt;
        }
        std::string out;
        while (pos_ < text_.size()) {
            const char c = text_[pos_++];
            if (c == '"') return out;
            if (static_cast<unsigned char>(c) < 0x20) {
                fail(error, "kontrolny znak w napisie");
                return std::nullopt;
            }
            if (c != '\\') {
                out.push_back(c);
                continue;
            }
            if (pos_ >= text_.size()) {
                fail(error, "niewkompletny escape");
                return std::nullopt;
            }
            const char esc = text_[pos_++];
            switch (esc) {
                case '"': out.push_back('"'); break;
                case '\\': out.push_back('\\'); break;
                case '/': out.push_back('/'); break;
                case 'b': out.push_back('\b'); break;
                case 'f': out.push_back('\f'); break;
                case 'n': out.push_back('\n'); break;
                case 'r': out.push_back('\r'); break;
                case 't': out.push_back('\t'); break;
                case 'u': {
                    auto cp = hex4(error);
                    if (!cp) return std::nullopt;
                    append_utf8(out, *cp);
                    break;
                }
                default:
                    fail(error, "nieznany escape");
                    return std::nullopt;
            }
        }
        fail(error, "nie zamknieto napisu");
        return std::nullopt;
    }

    std::optional<Value> value_(int depth, std::string& error) {
        if (depth > 64) {
            fail(error, "zagniezdzenie JSON > 64");
            return std::nullopt;
        }
        skip_ws();
        if (pos_ >= text_.size()) {
            fail(error, "pusty dokument");
            return std::nullopt;
        }
        Value result;
        const char c = text_[pos_];
        if (c == '{') {
            ++pos_;
            result.type_ = Value::Type::Object;
            if (consume('}')) return result;
            while (true) {
                auto key = string_(error);
                if (!key) return std::nullopt;
                if (!consume(':')) {
                    fail(error, "oczekiwano ':' po kluczu");
                    return std::nullopt;
                }
                auto child = value_(depth + 1, error);
                if (!child) return std::nullopt;
                result.object_.emplace_back(std::move(*key), std::move(*child));
                if (consume('}')) return result;
                if (!consume(',')) {
                    fail(error, "oczekiwano ',' lub '}'");
                    return std::nullopt;
                }
            }
        }
        if (c == '[') {
            ++pos_;
            result.type_ = Value::Type::Array;
            if (consume(']')) return result;
            while (true) {
                auto child = value_(depth + 1, error);
                if (!child) return std::nullopt;
                result.array_.push_back(std::move(*child));
                if (consume(']')) return result;
                if (!consume(',')) {
                    fail(error, "oczekiwano ',' lub ']'");
                    return std::nullopt;
                }
            }
        }
        if (c == '"') {
            auto text = string_(error);
            if (!text) return std::nullopt;
            result.type_ = Value::Type::String;
            result.text_ = std::move(*text);
            return result;
        }
        if (text_.substr(pos_, 4) == "true") {
            pos_ += 4;
            result.type_ = Value::Type::Bool;
            result.bool_ = true;
            return result;
        }
        if (text_.substr(pos_, 5) == "false") {
            pos_ += 5;
            result.type_ = Value::Type::Bool;
            result.bool_ = false;
            return result;
        }
        if (text_.substr(pos_, 4) == "null") {
            pos_ += 4;
            return result;  // Null jest domyslnym typem
        }
        const std::size_t start = pos_;
        if (pos_ < text_.size() && (text_[pos_] == '-' || text_[pos_] == '+')) ++pos_;
        bool digits = false;
        while (pos_ < text_.size() &&
               ((text_[pos_] >= '0' && text_[pos_] <= '9') ||
                text_[pos_] == '.' || text_[pos_] == 'e' || text_[pos_] == 'E' ||
                text_[pos_] == '-' || text_[pos_] == '+')) {
            if (text_[pos_] >= '0' && text_[pos_] <= '9') digits = true;
            ++pos_;
        }
        if (!digits) {
            fail(error, "nieznaleziono wartosci JSON");
            return std::nullopt;
        }
        std::string number(text_.substr(start, pos_ - start));
        char* end = nullptr;
        result.type_ = Value::Type::Number;
        result.number_ = std::strtod(number.c_str(), &end);
        if (end != number.c_str() + number.size() || !std::isfinite(result.number_)) {
            fail(error, "zla liczba");
            return std::nullopt;
        }
        return result;
    }
};

std::optional<Value> parse(std::string_view input, std::string& error) {
    Reader reader(input);
    return reader.document(error);
}

std::optional<Value> parse_one(std::string_view input, std::size_t& consumed,
                               std::string& error) {
    Reader reader(input);
    auto value = reader.one(error);
    consumed = reader.consumed_;
    return value;
}

}  // namespace kobuz::json
