// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// v4 皮肤需要嵌套的 JSON（effects 数组、assets 对象……），原来的扁平解析器只认一层键值。
// 这是一个小而严格的 JSON 解析器：只用于皮肤文件，输入来自网上下载，所以
//   - 嵌套最多 32 层、节点最多 65536 个、字符串最长 4 MB（贴图 base64）；
//   - 严格按 RFC 8259：不接受注释、尾逗号、单引号、NaN；
//   - 解析失败给出字节位置，不抛异常。
// 平台无关。

#include <cstddef>
#include <memory>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace openime::fx {

class Json {
public:
    enum class Kind { null, boolean, number, string, array, object };

    Kind kind() const { return kind_; }
    bool is_null() const { return kind_ == Kind::null; }
    bool is_number() const { return kind_ == Kind::number; }
    bool is_string() const { return kind_ == Kind::string; }
    bool is_array() const { return kind_ == Kind::array; }
    bool is_object() const { return kind_ == Kind::object; }
    bool is_bool() const { return kind_ == Kind::boolean; }

    double number(double fallback = 0) const { return kind_ == Kind::number ? number_ : fallback; }
    bool boolean(bool fallback = false) const { return kind_ == Kind::boolean ? boolean_ : fallback; }
    const std::string& string() const { return string_; }
    const std::vector<Json>& items() const { return items_; }
    const std::vector<std::pair<std::string, Json>>& members() const { return members_; }

    // 对象取键；没有或不是对象时返回一个共享的 null。
    const Json& operator[](std::string_view key) const;
    bool has(std::string_view key) const;

    static Json make_number(double value);
    static Json make_bool(bool value);
    static Json make_string(std::string value);
    static Json make_object(std::vector<std::pair<std::string, Json>> members);
    static Json make_array(std::vector<Json> items);

private:
    friend class JsonParser;
    Kind kind_ = Kind::null;
    bool boolean_ = false;
    double number_ = 0;
    std::string string_;
    std::vector<Json> items_;
    std::vector<std::pair<std::string, Json>> members_;
};

struct JsonResult {
    bool ok = false;
    Json value;
    std::string error;
    size_t position = 0;
};

inline constexpr size_t json_max_depth = 32;
inline constexpr size_t json_max_nodes = 65536;
inline constexpr size_t json_max_string = 4 * 1024 * 1024;

JsonResult parse_json(std::string_view text);

}  // namespace openime::fx
