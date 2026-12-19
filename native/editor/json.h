// json.h - a minimal JSON reader (objects, arrays, strings, numbers, bools, null).
// Enough for the UI layout files; not a general-purpose library.
#pragma once

#include <cstdlib>
#include <cstring>
#include <map>
#include <memory>
#include <string>
#include <vector>

namespace pwx {

struct Json
{
    enum Type { Null, Bool, Number, String, Array, Object } type = Null;
    bool b = false;
    double num = 0.0;
    std::string str;
    std::vector<Json> arr;
    std::vector<std::pair<std::string, Json>> obj;

    const Json& operator[](const char* key) const
    {
        static const Json none;
        if (type != Object) return none;
        for (const auto& kv : obj) if (kv.first == key) return kv.second;
        return none;
    }
    const Json& operator[](size_t i) const
    {
        static const Json none;
        return (type == Array && i < arr.size()) ? arr[i] : none;
    }
    size_t size() const { return type == Array ? arr.size() : (type == Object ? obj.size() : 0); }
    bool has(const char* key) const { return (*this)[key].type != Null; }
    double asNum(double def = 0.0) const { return type == Number ? num : (type == Bool ? (b ? 1.0 : 0.0) : def); }
    int asInt(int def = 0) const { return type == Number ? (int)num : def; }
    bool asBool(bool def = false) const { return type == Bool ? b : (type == Number ? num != 0.0 : def); }
    std::string asStr(const std::string& def = "") const { return type == String ? str : def; }

    static bool parse(const std::string& text, Json& out, std::string* err = nullptr)
    {
        const char* p = text.c_str();
        const char* end = p + text.size();
        bool ok = parseValue(p, end, out);
        skipWs(p, end);
        if (ok && p != end) ok = false;
        if (!ok && err) *err = "JSON syntax error near offset " + std::to_string((size_t)(p - text.c_str()));
        return ok;
    }

private:
    static void skipWs(const char*& p, const char* end) { while (p < end && (*p == ' ' || *p == '\n' || *p == '\r' || *p == '\t')) ++p; }

    static bool parseString(const char*& p, const char* end, std::string& s)
    {
        if (p >= end || *p != '"') return false;
        ++p;
        while (p < end && *p != '"')
        {
            if (*p == '\\' && p + 1 < end)
            {
                ++p;
                switch (*p)
                {
                    case 'n': s += '\n'; break;
                    case 't': s += '\t'; break;
                    case 'r': s += '\r'; break;
                    case 'b': s += '\b'; break;
                    case 'f': s += '\f'; break;
                    case 'u':
                    {
                        if (p + 4 >= end) return false;
                        unsigned cp = (unsigned)std::strtoul(std::string(p + 1, p + 5).c_str(), nullptr, 16);
                        p += 4;
                        if (cp < 0x80) s += (char)cp;
                        else if (cp < 0x800) { s += (char)(0xC0 | (cp >> 6)); s += (char)(0x80 | (cp & 0x3F)); }
                        else { s += (char)(0xE0 | (cp >> 12)); s += (char)(0x80 | ((cp >> 6) & 0x3F)); s += (char)(0x80 | (cp & 0x3F)); }
                        break;
                    }
                    default: s += *p; break;
                }
                ++p;
            }
            else s += *p++;
        }
        if (p >= end) return false;
        ++p;
        return true;
    }

    static bool parseValue(const char*& p, const char* end, Json& v)
    {
        skipWs(p, end);
        if (p >= end) return false;
        if (*p == '{')
        {
            v.type = Object; ++p; skipWs(p, end);
            if (p < end && *p == '}') { ++p; return true; }
            while (p < end)
            {
                skipWs(p, end);
                std::string key;
                if (!parseString(p, end, key)) return false;
                skipWs(p, end);
                if (p >= end || *p != ':') return false;
                ++p;
                Json child;
                if (!parseValue(p, end, child)) return false;
                v.obj.emplace_back(std::move(key), std::move(child));
                skipWs(p, end);
                if (p < end && *p == ',') { ++p; continue; }
                if (p < end && *p == '}') { ++p; return true; }
                return false;
            }
            return false;
        }
        if (*p == '[')
        {
            v.type = Array; ++p; skipWs(p, end);
            if (p < end && *p == ']') { ++p; return true; }
            while (p < end)
            {
                Json child;
                if (!parseValue(p, end, child)) return false;
                v.arr.push_back(std::move(child));
                skipWs(p, end);
                if (p < end && *p == ',') { ++p; continue; }
                if (p < end && *p == ']') { ++p; return true; }
                return false;
            }
            return false;
        }
        if (*p == '"') { v.type = String; return parseString(p, end, v.str); }
        if (!std::strncmp(p, "true", 4)) { v.type = Bool; v.b = true; p += 4; return true; }
        if (!std::strncmp(p, "false", 5)) { v.type = Bool; v.b = false; p += 5; return true; }
        if (!std::strncmp(p, "null", 4)) { v.type = Null; p += 4; return true; }
        char* e = nullptr;
        v.num = std::strtod(p, &e);
        if (e == p) return false;
        v.type = Number;
        p = e;
        return true;
    }
};

} // namespace pwx
