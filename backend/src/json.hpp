// A small dependency-free JSON value/parser used by the bluff server.
// It intentionally supports only the JSON needed by the protocol, but it is
// still a complete RFC 8259 value parser (UTF-8 strings, escapes, nesting).
#pragma once

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdint>
#include <iomanip>
#include <limits>
#include <locale>
#include <map>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

namespace bluff {

class Json {
 public:
  enum class Type { Null, Bool, Int, Double, String, Array, Object };
  using Array = std::vector<Json>;
  using Object = std::map<std::string, Json>;

  Json() : type_(Type::Null) {}
  Json(std::nullptr_t) : type_(Type::Null) {}
  Json(bool value) : type_(Type::Bool), bool_(value) {}
  Json(int value) : type_(Type::Int), int_(value) {}
  Json(long long value) : type_(Type::Int), int_(value) {}
  Json(unsigned value) : type_(Type::Int), int_(static_cast<long long>(value)) {}
  Json(double value) : type_(Type::Double), double_(value) {}
  Json(const char* value) : type_(Type::String), string_(value ? value : "") {}
  Json(std::string value) : type_(Type::String), string_(std::move(value)) {}

  static Json array() {
    Json value;
    value.type_ = Type::Array;
    return value;
  }
  static Json object() {
    Json value;
    value.type_ = Type::Object;
    return value;
  }

  Type type() const { return type_; }
  bool isNull() const { return type_ == Type::Null; }
  bool isBool() const { return type_ == Type::Bool; }
  bool isInt() const { return type_ == Type::Int; }
  bool isNumber() const { return type_ == Type::Int || type_ == Type::Double; }
  bool isString() const { return type_ == Type::String; }
  bool isArray() const { return type_ == Type::Array; }
  bool isObject() const { return type_ == Type::Object; }

  bool asBool() const { return bool_; }
  long long asInt() const {
    if (type_ == Type::Int) return int_;
    if (type_ == Type::Double) return static_cast<long long>(double_);
    return 0;
  }
  double asDouble() const {
    if (type_ == Type::Double) return double_;
    if (type_ == Type::Int) return static_cast<double>(int_);
    return 0.0;
  }
  const std::string& asString() const { return string_; }
  const Array& asArray() const { return array_; }
  const Object& asObject() const { return object_; }

  bool contains(const std::string& key) const {
    return type_ == Type::Object && object_.find(key) != object_.end();
  }
  std::size_t size() const {
    if (type_ == Type::Array) return array_.size();
    if (type_ == Type::Object) return object_.size();
    return 0;
  }

  Json& operator[](const std::string& key) {
    if (type_ != Type::Object) {
      type_ = Type::Object;
      object_.clear();
    }
    return object_[key];
  }
  const Json& operator[](const std::string& key) const {
    static const Json null;
    if (type_ != Type::Object) return null;
    auto it = object_.find(key);
    return it == object_.end() ? null : it->second;
  }
  Json& operator[](std::size_t index) {
    if (type_ != Type::Array) {
      type_ = Type::Array;
      array_.clear();
    }
    if (index >= array_.size()) array_.resize(index + 1);
    return array_[index];
  }
  const Json& operator[](std::size_t index) const {
    static const Json null;
    if (type_ != Type::Array || index >= array_.size()) return null;
    return array_[index];
  }

  Json& set(const std::string& key, Json value) {
    (*this)[key] = std::move(value);
    return *this;
  }
  Json& push(Json value) {
    if (type_ != Type::Array) {
      type_ = Type::Array;
      array_.clear();
    }
    array_.push_back(std::move(value));
    return *this;
  }

  std::string dump() const {
    std::ostringstream out;
    out.imbue(std::locale::classic());
    writeTo(out);
    return out.str();
  }

  static bool parse(const std::string& text, Json& out, std::string& error) {
    Parser parser(text);
    if (!parser.parse(out, error)) return false;
    return true;
  }

 private:
  Type type_ = Type::Null;
  bool bool_ = false;
  long long int_ = 0;
  double double_ = 0.0;
  std::string string_;
  Array array_;
  Object object_;

  static void writeEscaped(std::ostream& out, const std::string& text) {
    out << '"';
    for (unsigned char c : text) {
      switch (c) {
        case '"': out << "\\\""; break;
        case '\\': out << "\\\\"; break;
        case '\b': out << "\\b"; break;
        case '\f': out << "\\f"; break;
        case '\n': out << "\\n"; break;
        case '\r': out << "\\r"; break;
        case '\t': out << "\\t"; break;
        default:
          if (c < 0x20) {
            static const char* hex = "0123456789abcdef";
            out << "\\u00" << hex[(c >> 4) & 0xF] << hex[c & 0xF];
          } else {
            out << static_cast<char>(c);
          }
      }
    }
    out << '"';
  }

  void writeTo(std::ostream& out) const {
    switch (type_) {
      case Type::Null: out << "null"; break;
      case Type::Bool: out << (bool_ ? "true" : "false"); break;
      case Type::Int: out << int_; break;
      case Type::Double: {
        if (std::isfinite(double_)) {
          out << std::setprecision(17) << double_;
        } else {
          out << "null";
        }
        break;
      }
      case Type::String: writeEscaped(out, string_); break;
      case Type::Array: {
        out << '[';
        for (std::size_t i = 0; i < array_.size(); ++i) {
          if (i) out << ',';
          array_[i].writeTo(out);
        }
        out << ']';
        break;
      }
      case Type::Object: {
        out << '{';
        bool first = true;
        for (const auto& entry : object_) {
          if (!first) out << ',';
          first = false;
          writeEscaped(out, entry.first);
          out << ':';
          entry.second.writeTo(out);
        }
        out << '}';
        break;
      }
    }
  }

  class Parser {
   public:
    explicit Parser(const std::string& text) : text_(text) {}

    bool parse(Json& out, std::string& error) {
      skipWs();
      if (!parseValue(out, error, 0)) return false;
      skipWs();
      if (pos_ != text_.size()) {
        error = "Unexpected trailing JSON data at byte " + std::to_string(pos_);
        return false;
      }
      return true;
    }

   private:
    const std::string& text_;
    std::size_t pos_ = 0;

    void skipWs() {
      while (pos_ < text_.size()) {
        char c = text_[pos_];
        if (c == ' ' || c == '\t' || c == '\r' || c == '\n') {
          ++pos_;
        } else {
          break;
        }
      }
    }

    bool fail(std::string& error, const std::string& message) {
      error = message + " at byte " + std::to_string(pos_);
      return false;
    }

    bool parseValue(Json& out, std::string& error, int depth) {
      if (depth > 64) return fail(error, "JSON nesting too deep");
      skipWs();
      if (pos_ >= text_.size()) return fail(error, "Unexpected end of JSON");
      char c = text_[pos_];
      switch (c) {
        case '{': return parseObject(out, error, depth + 1);
        case '[': return parseArray(out, error, depth + 1);
        case '"': {
          std::string value;
          if (!parseString(value, error)) return false;
          out = Json(std::move(value));
          return true;
        }
        case 't':
          if (text_.compare(pos_, 4, "true") == 0) {
            pos_ += 4;
            out = Json(true);
            return true;
          }
          return fail(error, "Invalid JSON literal");
        case 'f':
          if (text_.compare(pos_, 5, "false") == 0) {
            pos_ += 5;
            out = Json(false);
            return true;
          }
          return fail(error, "Invalid JSON literal");
        case 'n':
          if (text_.compare(pos_, 4, "null") == 0) {
            pos_ += 4;
            out = Json();
            return true;
          }
          return fail(error, "Invalid JSON literal");
        default:
          if (c == '-' || (c >= '0' && c <= '9')) {
            return parseNumber(out, error);
          }
          return fail(error, "Unexpected character in JSON");
      }
    }

    bool parseObject(Json& out, std::string& error, int depth) {
      ++pos_;  // {
      out = Json::object();
      skipWs();
      if (pos_ < text_.size() && text_[pos_] == '}') {
        ++pos_;
        return true;
      }
      while (true) {
        skipWs();
        if (pos_ >= text_.size() || text_[pos_] != '"') {
          return fail(error, "Expected object key");
        }
        std::string key;
        if (!parseString(key, error)) return false;
        skipWs();
        if (pos_ >= text_.size() || text_[pos_] != ':') {
          return fail(error, "Expected ':' after object key");
        }
        ++pos_;
        Json value;
        if (!parseValue(value, error, depth)) return false;
        out.object_[std::move(key)] = std::move(value);
        skipWs();
        if (pos_ >= text_.size()) return fail(error, "Unterminated object");
        if (text_[pos_] == ',') {
          ++pos_;
          continue;
        }
        if (text_[pos_] == '}') {
          ++pos_;
          return true;
        }
        return fail(error, "Expected ',' or '}' in object");
      }
    }

    bool parseArray(Json& out, std::string& error, int depth) {
      ++pos_;  // [
      out = Json::array();
      skipWs();
      if (pos_ < text_.size() && text_[pos_] == ']') {
        ++pos_;
        return true;
      }
      while (true) {
        Json value;
        if (!parseValue(value, error, depth)) return false;
        out.array_.push_back(std::move(value));
        skipWs();
        if (pos_ >= text_.size()) return fail(error, "Unterminated array");
        if (text_[pos_] == ',') {
          ++pos_;
          continue;
        }
        if (text_[pos_] == ']') {
          ++pos_;
          return true;
        }
        return fail(error, "Expected ',' or ']' in array");
      }
    }

    static void appendUtf8(std::string& out, unsigned codepoint) {
      if (codepoint <= 0x7F) {
        out.push_back(static_cast<char>(codepoint));
      } else if (codepoint <= 0x7FF) {
        out.push_back(static_cast<char>(0xC0 | (codepoint >> 6)));
        out.push_back(static_cast<char>(0x80 | (codepoint & 0x3F)));
      } else if (codepoint <= 0xFFFF) {
        out.push_back(static_cast<char>(0xE0 | (codepoint >> 12)));
        out.push_back(static_cast<char>(0x80 | ((codepoint >> 6) & 0x3F)));
        out.push_back(static_cast<char>(0x80 | (codepoint & 0x3F)));
      } else {
        out.push_back(static_cast<char>(0xF0 | (codepoint >> 18)));
        out.push_back(static_cast<char>(0x80 | ((codepoint >> 12) & 0x3F)));
        out.push_back(static_cast<char>(0x80 | ((codepoint >> 6) & 0x3F)));
        out.push_back(static_cast<char>(0x80 | (codepoint & 0x3F)));
      }
    }

    bool parseHex4(unsigned& value, std::string& error) {
      if (pos_ + 4 > text_.size()) return fail(error, "Short \\u escape");
      unsigned result = 0;
      for (int i = 0; i < 4; ++i) {
        char c = text_[pos_++];
        result <<= 4;
        if (c >= '0' && c <= '9') result |= static_cast<unsigned>(c - '0');
        else if (c >= 'a' && c <= 'f') result |= static_cast<unsigned>(c - 'a' + 10);
        else if (c >= 'A' && c <= 'F') result |= static_cast<unsigned>(c - 'A' + 10);
        else return fail(error, "Invalid \\u escape");
      }
      value = result;
      return true;
    }

    bool parseString(std::string& out, std::string& error) {
      ++pos_;  // opening quote
      out.clear();
      while (pos_ < text_.size()) {
        unsigned char c = static_cast<unsigned char>(text_[pos_++]);
        if (c == '"') return true;
        if (c == '\\') {
          if (pos_ >= text_.size()) return fail(error, "Unterminated escape");
          char esc = text_[pos_++];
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
              unsigned high = 0;
              if (!parseHex4(high, error)) return false;
              unsigned codepoint = high;
              if (high >= 0xD800 && high <= 0xDBFF) {
                if (pos_ + 1 < text_.size() && text_[pos_] == '\\' && text_[pos_ + 1] == 'u') {
                  pos_ += 2;
                  unsigned low = 0;
                  if (!parseHex4(low, error)) return false;
                  if (low < 0xDC00 || low > 0xDFFF) {
                    return fail(error, "Invalid UTF-16 surrogate pair");
                  }
                  codepoint = 0x10000 + ((high - 0xD800) << 10) + (low - 0xDC00);
                } else {
                  return fail(error, "Missing low surrogate");
                }
              } else if (high >= 0xDC00 && high <= 0xDFFF) {
                return fail(error, "Unexpected low surrogate");
              }
              appendUtf8(out, codepoint);
              break;
            }
            default:
              return fail(error, "Invalid string escape");
          }
        } else {
          if (c < 0x20) return fail(error, "Control character in string");
          out.push_back(static_cast<char>(c));
        }
      }
      return fail(error, "Unterminated string");
    }

    bool parseNumber(Json& out, std::string& error) {
      std::size_t start = pos_;
      if (pos_ < text_.size() && text_[pos_] == '-') ++pos_;
      if (pos_ >= text_.size()) return fail(error, "Invalid number");
      if (text_[pos_] == '0') {
        ++pos_;
      } else if (text_[pos_] >= '1' && text_[pos_] <= '9') {
        while (pos_ < text_.size() && std::isdigit(static_cast<unsigned char>(text_[pos_]))) ++pos_;
      } else {
        return fail(error, "Invalid number");
      }
      bool isDouble = false;
      if (pos_ < text_.size() && text_[pos_] == '.') {
        isDouble = true;
        ++pos_;
        if (pos_ >= text_.size() || !std::isdigit(static_cast<unsigned char>(text_[pos_]))) {
          return fail(error, "Invalid number fraction");
        }
        while (pos_ < text_.size() && std::isdigit(static_cast<unsigned char>(text_[pos_]))) ++pos_;
      }
      if (pos_ < text_.size() && (text_[pos_] == 'e' || text_[pos_] == 'E')) {
        isDouble = true;
        ++pos_;
        if (pos_ < text_.size() && (text_[pos_] == '+' || text_[pos_] == '-')) ++pos_;
        if (pos_ >= text_.size() || !std::isdigit(static_cast<unsigned char>(text_[pos_]))) {
          return fail(error, "Invalid number exponent");
        }
        while (pos_ < text_.size() && std::isdigit(static_cast<unsigned char>(text_[pos_]))) ++pos_;
      }
      std::string token = text_.substr(start, pos_ - start);
      try {
        if (!isDouble) {
          long long value = std::stoll(token);
          out = Json(value);
        } else {
          double value = std::stod(token);
          out = Json(value);
        }
      } catch (const std::exception&) {
        return fail(error, "Number out of range");
      }
      return true;
    }
  };
};

}  // namespace bluff
