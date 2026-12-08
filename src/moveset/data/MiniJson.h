#pragma once
// -------------------------------------------------------------
//  MiniJson -- tiny read-only JSON DOM for the editor's own small data files
//  (res/effects/data.json, <moveset>/polaris/effect.json). Objects keep key order.
//  Not a general-purpose parser: no \u surrogate handling beyond BMP, numbers as double.
// -------------------------------------------------------------
#include <string>
#include <vector>
#include <utility>
#include <cstdlib>
#include <cstdio>

namespace MiniJson {

struct Value {
    enum Type { Null, Bool, Number, String, Array, Object } type = Null;
    bool        b = false;
    double      num = 0.0;
    std::string str;
    std::vector<Value> arr;
    std::vector<std::pair<std::string, Value>> obj;

    const Value* Get(const char* key) const {
        if (type != Object) return nullptr;
        for (const auto& kv : obj) if (kv.first == key) return &kv.second;
        return nullptr;
    }
    std::string GetStr(const char* key, const std::string& def = {}) const {
        const Value* v = Get(key); return (v && v->type == String) ? v->str : def;
    }
    int GetInt(const char* key, int def = 0) const {
        const Value* v = Get(key); return (v && v->type == Number) ? (int)v->num : def;
    }
};

class Parser {
public:
    explicit Parser(const std::string& s) : s_(s) {}
    bool Parse(Value& out) { pos_ = 0; Ws(); if (!ParseValue(out)) return false; Ws(); return pos_ == s_.size(); }

private:
    const std::string& s_;
    size_t pos_ = 0;

    void Ws() { while (pos_ < s_.size() && (s_[pos_] == ' ' || s_[pos_] == '\t' || s_[pos_] == '\n' || s_[pos_] == '\r')) ++pos_; }
    bool Lit(const char* l) {
        size_t n = 0; while (l[n]) ++n;
        if (s_.compare(pos_, n, l) != 0) return false;
        pos_ += n; return true;
    }
    bool ParseValue(Value& v) {
        if (pos_ >= s_.size()) return false;
        char c = s_[pos_];
        if (c == '{') return ParseObject(v);
        if (c == '[') return ParseArray(v);
        if (c == '"') { v.type = Value::String; return ParseString(v.str); }
        if (c == 't') { v.type = Value::Bool; v.b = true;  return Lit("true"); }
        if (c == 'f') { v.type = Value::Bool; v.b = false; return Lit("false"); }
        if (c == 'n') { v.type = Value::Null; return Lit("null"); }
        if (c == '-' || (c >= '0' && c <= '9')) {
            char* end = nullptr;
            v.type = Value::Number;
            v.num = strtod(s_.c_str() + pos_, &end);
            size_t used = (size_t)(end - (s_.c_str() + pos_));
            if (!used) return false;
            pos_ += used; return true;
        }
        return false;
    }
    bool ParseString(std::string& out) {
        if (s_[pos_] != '"') return false;
        ++pos_;
        out.clear();
        while (pos_ < s_.size()) {
            char c = s_[pos_++];
            if (c == '"') return true;
            if (c != '\\') { out += c; continue; }
            if (pos_ >= s_.size()) return false;
            char e = s_[pos_++];
            switch (e) {
                case 'n': out += '\n'; break;
                case 't': out += '\t'; break;
                case 'r': out += '\r'; break;
                case 'b': out += '\b'; break;
                case 'f': out += '\f'; break;
                case 'u': {
                    if (pos_ + 4 > s_.size()) return false;
                    unsigned cp = (unsigned)strtoul(s_.substr(pos_, 4).c_str(), nullptr, 16);
                    pos_ += 4;
                    if (cp < 0x80) out += (char)cp;
                    else if (cp < 0x800) { out += (char)(0xC0 | (cp >> 6)); out += (char)(0x80 | (cp & 0x3F)); }
                    else { out += (char)(0xE0 | (cp >> 12)); out += (char)(0x80 | ((cp >> 6) & 0x3F)); out += (char)(0x80 | (cp & 0x3F)); }
                    break;
                }
                default: out += e; break;   // \" \\ \/
            }
        }
        return false;
    }
    bool ParseArray(Value& v) {
        v.type = Value::Array; ++pos_; Ws();
        if (pos_ < s_.size() && s_[pos_] == ']') { ++pos_; return true; }
        while (true) {
            Value item; Ws();
            if (!ParseValue(item)) return false;
            v.arr.push_back(std::move(item)); Ws();
            if (pos_ >= s_.size()) return false;
            if (s_[pos_] == ',') { ++pos_; continue; }
            if (s_[pos_] == ']') { ++pos_; return true; }
            return false;
        }
    }
    bool ParseObject(Value& v) {
        v.type = Value::Object; ++pos_; Ws();
        if (pos_ < s_.size() && s_[pos_] == '}') { ++pos_; return true; }
        while (true) {
            Ws();
            std::string key;
            if (pos_ >= s_.size() || !ParseString(key)) return false;
            Ws();
            if (pos_ >= s_.size() || s_[pos_] != ':') return false;
            ++pos_; Ws();
            Value item;
            if (!ParseValue(item)) return false;
            v.obj.emplace_back(std::move(key), std::move(item)); Ws();
            if (pos_ >= s_.size()) return false;
            if (s_[pos_] == ',') { ++pos_; continue; }
            if (s_[pos_] == '}') { ++pos_; return true; }
            return false;
        }
    }
};

inline bool ParseFile(const std::string& path, Value& out)
{
    FILE* f = nullptr;
    if (fopen_s(&f, path.c_str(), "rb") != 0 || !f) return false;
    fseek(f, 0, SEEK_END); long sz = ftell(f); fseek(f, 0, SEEK_SET);
    std::string s(sz > 0 ? (size_t)sz : 0, '\0');
    if (sz > 0) fread(&s[0], 1, (size_t)sz, f);
    fclose(f);
    if (s.size() >= 3 && (unsigned char)s[0] == 0xEF && (unsigned char)s[1] == 0xBB && (unsigned char)s[2] == 0xBF) s.erase(0, 3);
    return Parser(s).Parse(out);
}

// JSON string literal (quotes included) for writing.
inline std::string Quote(const std::string& s)
{
    std::string r = "\"";
    for (char c : s) {
        if (c == '"' || c == '\\') { r += '\\'; r += c; }
        else if (c == '\n') r += "\\n";
        else if (c == '\r') r += "\\r";
        else if (c == '\t') r += "\\t";
        else r += c;
    }
    return r + "\"";
}

} // namespace MiniJson
