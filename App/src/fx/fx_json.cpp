// SPDX-License-Identifier: GPL-3.0-or-later
#include "fx_json.h"

#include <algorithm>
#include <cmath>

namespace openime::fx {

namespace {
const Json& null_json() {
    static const Json value;
    return value;
}
}  // namespace

const Json& Json::operator[](std::string_view key) const {
    if (kind_ == Kind::object)
        for (const auto& [name, value] : members_)
            if (name == key) return value;
    return null_json();
}

bool Json::has(std::string_view key) const {
    if (kind_ != Kind::object) return false;
    for (const auto& member : members_)
        if (member.first == key) return true;
    return false;
}

Json Json::make_bool(bool value) {
    Json json;
    json.kind_ = Kind::boolean;
    json.boolean_ = value;
    return json;
}

Json Json::make_number(double value) {
    Json json;
    json.kind_ = Kind::number;
    json.number_ = value;
    return json;
}

Json Json::make_object(std::vector<std::pair<std::string, Json>> members) {
    Json json;
    json.kind_ = Kind::object;
    json.members_ = std::move(members);
    return json;
}

Json Json::make_array(std::vector<Json> items) {
    Json json;
    json.kind_ = Kind::array;
    json.items_ = std::move(items);
    return json;
}

Json Json::make_string(std::string value) {
    Json json;
    json.kind_ = Kind::string;
    json.string_ = std::move(value);
    return json;
}

class JsonParser {
public:
    explicit JsonParser(std::string_view text) : s_(text) {}

    JsonResult run() {
        JsonResult result;
        // 允许开头的 UTF-8 BOM（记事本另存的文件常带）。
        if (s_.substr(0, 3) == "\xEF\xBB\xBF") pos_ = 3;
        skip();
        if (!value(result.value, 0)) {
            result.error = error_;
            result.position = error_pos_;
            return result;
        }
        skip();
        if (pos_ != s_.size()) {
            result.error = "JSON 后面多了东西";
            result.position = pos_;
            return result;
        }
        result.ok = true;
        return result;
    }

private:
    bool fail(const char* message) {
        if (error_.empty()) {
            error_ = message;
            error_pos_ = pos_;
        }
        return false;
    }
    void skip() {
        while (pos_ < s_.size() && (s_[pos_] == ' ' || s_[pos_] == '\t' || s_[pos_] == '\n' || s_[pos_] == '\r'))
            ++pos_;
    }
    bool literal(std::string_view word) {
        if (s_.substr(pos_, word.size()) != word) return fail("不认识的值");
        pos_ += word.size();
        return true;
    }

    bool value(Json& out, size_t depth) {
        if (++nodes_ > json_max_nodes) return fail("JSON 节点太多");
        if (pos_ >= s_.size()) return fail("JSON 不完整");
        switch (s_[pos_]) {
        case '{': return object(out, depth);
        case '[': return array(out, depth);
        case '"':
            out.kind_ = Json::Kind::string;
            return string(out.string_);
        case 't':
            out.kind_ = Json::Kind::boolean;
            out.boolean_ = true;
            return literal("true");
        case 'f':
            out.kind_ = Json::Kind::boolean;
            out.boolean_ = false;
            return literal("false");
        case 'n':
            out.kind_ = Json::Kind::null;
            return literal("null");
        default:
            out.kind_ = Json::Kind::number;
            return number(out.number_);
        }
    }

    bool object(Json& out, size_t depth) {
        if (depth + 1 > json_max_depth) return fail("JSON 嵌套太深");
        out.kind_ = Json::Kind::object;
        ++pos_;
        skip();
        if (pos_ < s_.size() && s_[pos_] == '}') {
            ++pos_;
            return true;
        }
        while (true) {
            skip();
            if (pos_ >= s_.size() || s_[pos_] != '"') return fail("这里应该是用双引号括起来的键");
            std::string key;
            if (!string(key)) return false;
            skip();
            if (pos_ >= s_.size() || s_[pos_] != ':') return fail("键后面缺少冒号");
            ++pos_;
            skip();
            Json item;
            if (!value(item, depth + 1)) return false;
            // 重复的键：后面的覆盖前面的（和大多数 JSON 库一致）。
            bool replaced = false;
            for (auto& member : out.members_) {
                if (member.first == key) {
                    member.second = std::move(item);
                    replaced = true;
                    break;
                }
            }
            if (!replaced) out.members_.emplace_back(std::move(key), std::move(item));
            skip();
            if (pos_ < s_.size() && s_[pos_] == ',') {
                ++pos_;
                continue;
            }
            if (pos_ < s_.size() && s_[pos_] == '}') {
                ++pos_;
                return true;
            }
            return fail("对象里缺少逗号或 }");
        }
    }

    bool array(Json& out, size_t depth) {
        if (depth + 1 > json_max_depth) return fail("JSON 嵌套太深");
        out.kind_ = Json::Kind::array;
        ++pos_;
        skip();
        if (pos_ < s_.size() && s_[pos_] == ']') {
            ++pos_;
            return true;
        }
        while (true) {
            skip();
            Json item;
            if (!value(item, depth + 1)) return false;
            out.items_.push_back(std::move(item));
            skip();
            if (pos_ < s_.size() && s_[pos_] == ',') {
                ++pos_;
                continue;
            }
            if (pos_ < s_.size() && s_[pos_] == ']') {
                ++pos_;
                return true;
            }
            return fail("数组里缺少逗号或 ]");
        }
    }

    static int hex(char c) {
        if (c >= '0' && c <= '9') return c - '0';
        if (c >= 'a' && c <= 'f') return c - 'a' + 10;
        if (c >= 'A' && c <= 'F') return c - 'A' + 10;
        return -1;
    }
    bool hex4(unsigned& out) {
        if (s_.size() - pos_ < 4) return fail("\\u 后面要有 4 位十六进制");
        out = 0;
        for (int k = 0; k < 4; ++k) {
            const int digit = hex(s_[pos_ + k]);
            if (digit < 0) return fail("\\u 后面要有 4 位十六进制");
            out = out * 16 + static_cast<unsigned>(digit);
        }
        pos_ += 4;
        return true;
    }
    static void utf8(std::string& out, unsigned code) {
        if (code < 0x80) {
            out += static_cast<char>(code);
        } else if (code < 0x800) {
            out += static_cast<char>(0xC0 | (code >> 6));
            out += static_cast<char>(0x80 | (code & 0x3F));
        } else if (code < 0x10000) {
            out += static_cast<char>(0xE0 | (code >> 12));
            out += static_cast<char>(0x80 | ((code >> 6) & 0x3F));
            out += static_cast<char>(0x80 | (code & 0x3F));
        } else {
            out += static_cast<char>(0xF0 | (code >> 18));
            out += static_cast<char>(0x80 | ((code >> 12) & 0x3F));
            out += static_cast<char>(0x80 | ((code >> 6) & 0x3F));
            out += static_cast<char>(0x80 | (code & 0x3F));
        }
    }

    bool string(std::string& out) {
        ++pos_;   // 开头的引号
        while (pos_ < s_.size()) {
            if (out.size() > json_max_string) return fail("字符串太长");
            const char c = s_[pos_++];
            if (c == '"') return true;
            if (static_cast<unsigned char>(c) < 0x20) return fail("字符串里不能有控制字符");
            if (c != '\\') {
                out += c;
                continue;
            }
            if (pos_ >= s_.size()) break;
            const char e = s_[pos_++];
            switch (e) {
            case '"': out += '"'; break;
            case '\\': out += '\\'; break;
            case '/': out += '/'; break;
            case 'b': out += '\b'; break;
            case 'f': out += '\f'; break;
            case 'n': out += '\n'; break;
            case 'r': out += '\r'; break;
            case 't': out += '\t'; break;
            case 'u': {
                unsigned code;
                if (!hex4(code)) return false;
                if (code >= 0xD800 && code <= 0xDBFF) {
                    unsigned low;
                    if (s_.substr(pos_, 2) != "\\u") return fail("代理对不完整");
                    pos_ += 2;
                    if (!hex4(low)) return false;
                    if (low < 0xDC00 || low > 0xDFFF) return fail("代理对不完整");
                    code = 0x10000 + ((code - 0xD800) << 10) + (low - 0xDC00);
                } else if (code >= 0xDC00 && code <= 0xDFFF) {
                    return fail("孤立的低位代理");
                }
                utf8(out, code);
                break;
            }
            default: return fail("不认识的转义");
            }
        }
        return fail("字符串没有结束");
    }

    bool number(double& out) {
        bool negative = false;
        if (s_[pos_] == '-') {
            negative = true;
            ++pos_;
        }
        if (pos_ >= s_.size() || s_[pos_] < '0' || s_[pos_] > '9') return fail("不认识的值");
        double mantissa = 0;
        int scale = 0, digits = 0;
        if (s_[pos_] == '0') {
            ++pos_;
        } else {
            while (pos_ < s_.size() && s_[pos_] >= '0' && s_[pos_] <= '9') {
                if (digits < 18) {
                    mantissa = mantissa * 10 + (s_[pos_] - '0');
                    ++digits;
                } else {
                    ++scale;
                }
                ++pos_;
            }
        }
        if (pos_ < s_.size() && s_[pos_] == '.') {
            ++pos_;
            if (pos_ >= s_.size() || s_[pos_] < '0' || s_[pos_] > '9') return fail("小数点后面要有数字");
            while (pos_ < s_.size() && s_[pos_] >= '0' && s_[pos_] <= '9') {
                if (digits < 18) {
                    mantissa = mantissa * 10 + (s_[pos_] - '0');
                    ++digits;
                    --scale;
                }
                ++pos_;
            }
        }
        if (pos_ < s_.size() && (s_[pos_] == 'e' || s_[pos_] == 'E')) {
            ++pos_;
            int sign = 1;
            if (pos_ < s_.size() && (s_[pos_] == '+' || s_[pos_] == '-')) sign = s_[pos_++] == '-' ? -1 : 1;
            if (pos_ >= s_.size() || s_[pos_] < '0' || s_[pos_] > '9') return fail("指数后面要有数字");
            int exponent = 0;
            while (pos_ < s_.size() && s_[pos_] >= '0' && s_[pos_] <= '9') {
                exponent = std::min(exponent * 10 + (s_[pos_] - '0'), 9999);
                ++pos_;
            }
            scale += sign * exponent;
        }
        const double value = mantissa * std::pow(10.0, scale < -400 ? -400 : scale > 400 ? 400 : scale);
        if (!std::isfinite(value)) return fail("数字太大");
        out = negative ? -value : value;
        return true;
    }

    std::string_view s_;
    size_t pos_ = 0;
    size_t nodes_ = 0;
    std::string error_;
    size_t error_pos_ = 0;
};

JsonResult parse_json(std::string_view text) { return JsonParser(text).run(); }

}  // namespace openime::fx
