#include "core/Config.h"

#include <spdlog/spdlog.h>

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <initializer_list>
#include <limits>
#include <map>
#include <stdexcept>
#include <sstream>
#include <utility>

#include <nlohmann/json.hpp>

#include "core/Paths.h"
#include "core/TextFormat.h"
#include "core/TextRender.h"
#include "world/tiling/Tiling.h"

namespace lw {

namespace {

using Json = nlohmann::json;

// nlohmann::json deliberately parses strict JSON. Keep comments out of the
// data model so _comment fields and JSONC comments have identical semantics.
bool parseJsonc(const std::string& text, Json& out, std::string* error = nullptr) {
    std::string stripped;
    stripped.reserve(text.size());
    bool inString = false;
    bool escaped = false;
    bool lineComment = false;
    bool blockComment = false;
    for (size_t i = 0; i < text.size(); ++i) {
        const char c = text[i];
        if (lineComment) {
            if (c == '\n') {
                lineComment = false;
                stripped.push_back(c);
            } else {
                stripped.push_back(' ');
            }
            continue;
        }
        if (blockComment) {
            if (c == '*' && i + 1 < text.size() && text[i + 1] == '/') {
                blockComment = false;
                stripped += "  ";
                ++i;
            } else {
                stripped.push_back(c == '\n' ? '\n' : ' ');
            }
            continue;
        }
        if (inString) {
            stripped.push_back(c);
            if (escaped) {
                escaped = false;
            } else if (c == '\\') {
                escaped = true;
            } else if (c == '"') {
                inString = false;
            }
            continue;
        }
        if (c == '"') {
            inString = true;
            stripped.push_back(c);
        } else if (c == '/' && i + 1 < text.size() && text[i + 1] == '/') {
            lineComment = true;
            stripped += "  ";
            ++i;
        } else if (c == '/' && i + 1 < text.size() && text[i + 1] == '*') {
            blockComment = true;
            stripped += "  ";
            ++i;
        } else {
            stripped.push_back(c);
        }
    }
    if (lineComment || blockComment) {
        if (error) *error = "unterminated JSONC comment";
        return false;
    }
    try {
        out = Json::parse(stripped);
    } catch (const std::exception& e) {
        if (error) *error = e.what();
        return false;
    }
    return true;
}

// 数值读取辅助：缺键/类型不符时返回默认值。
// 类型不符只记警告并把该键退回默认，**不抛异常**——抛异常会被 loadConfigText 的外层 catch
// 捕获并整份回退内置默认，玩家一处手误就会丢失全部自定义配置（2026-09 修复，见 M1）。
double getNum(const Json& j, const char* key, double def) {
    if (j.contains(key)) {
        if (!j[key].is_number()) {
            spdlog::warn("config key '{}' must be a number (got {}); using default {}", key,
                         j[key].type_name(), def);
            return def;
        }
        return j[key].get<double>();
    }
    return def;
}
int getInt(const Json& j, const char* key, int def) {
    if (j.contains(key)) {
        if (!j[key].is_number_integer()) {
            spdlog::warn("config key '{}' must be an integer (got {}); using default {}", key,
                         j[key].type_name(), def);
            return def;
        }
        return j[key].get<int>();
    }
    return def;
}
std::string getStr(const Json& j, const char* key, const std::string& def) {
    if (j.contains(key)) {
        if (!j[key].is_string()) {
            spdlog::warn("config key '{}' must be a string (got {}); using default '{}'", key,
                         j[key].type_name(), def);
            return def;
        }
        return j[key].get<std::string>();
    }
    return def;
}
bool getBool(const Json& j, const char* key, bool def) {
    if (j.contains(key)) {
        if (!j[key].is_boolean()) {
            spdlog::warn("config key '{}' must be boolean (got {}); using default {}", key,
                         j[key].type_name(), def);
            return def;
        }
        return j[key].get<bool>();
    }
    return def;
}

bool readJsonFile(const std::string& path, Json& out, const char* kind) {
    std::ifstream ifs(path);
    if (!ifs.is_open()) {
        spdlog::warn("{} file '{}' not found", kind, path);
        return false;
    }
    std::ostringstream text;
    text << ifs.rdbuf();
    std::string error;
    if (!parseJsonc(text.str(), out, &error)) {
        spdlog::warn("{} file '{}' parse failed: {}", kind, path, error);
        return false;
    }
    if (!out.is_object()) {
        spdlog::warn("{} file '{}' must contain a JSON object", kind, path);
        return false;
    }
    return true;
}

bool readAssetWithDefault(const std::string& path, Json& out, const char* kind) {
    if (readJsonFile(path, out, kind)) return true;
    const std::string fallback = (std::filesystem::path(kConfigDefaultDir)
                                  / std::filesystem::path(path).filename())
                                     .string();
    if (fallback == path) return false;
    if (!readJsonFile(fallback, out, kind)) return false;
    spdlog::warn("{} file '{}' unavailable; using default '{}'", kind, path, fallback);
    return true;
}

// ---- CSV 侧车表（2026-09：units/factions/techs 的"几乎必填且内容单一"列外置）----
// 三个记录表分片的核心列改为 CSV 主表；jsonc 只保留各记录的独有/可选字段，按连接键叠加。
// CSV 约定（详见 .docs/配置说明.md）：
//   - UTF-8 BOM 自动跳过；空行与整行以 '#' 开头的注释跳过（行首允许空白）。
//   - 第一条非注释行为表头；列名去首尾空白，末尾空列（多写的逗号）忽略。
//   - 字段可用双引号包裹以承载逗号/换行/双引号（"" 转义）；未加引号时去首尾空白。
//   - 列数与表头不符的行丢弃并告警；数字/颜色单元格非法时该键退回 jsonc/内置默认。
//   - CSV 缺失时 jsonc 独占该段（向后兼容；导出时 A/B 目录均需带上 CSV）。
enum class CsvCell { Number, Integer, String, ColorRgb, StringList };

// RGB 三列的后缀（注意不是连续字符：'R'+1 = 'S'）。
constexpr char kColorChannelSuffix[3] = {'R', 'G', 'B'};

struct CsvColumnSpec {
    const char* column;  // CSV 列名（ColorRgb 用 <column>R/<column>G/<column>B）
    const char* key;     // 目标 JSON 键名（ColorRgb/StringList 映射为数组）
    CsvCell type;
};

struct CsvTable {
    std::vector<std::string> header;
    std::vector<std::vector<std::string>> rows;
    int columnIndex(const std::string& name) const {
        for (size_t i = 0; i < header.size(); ++i)
            if (header[i] == name) return static_cast<int>(i);
        return -1;
    }
    const std::string& cell(const std::vector<std::string>& row, int col) const {
        static const std::string kEmpty;
        if (col < 0 || col >= static_cast<int>(row.size())) return kEmpty;
        return row[static_cast<size_t>(col)];
    }
};

std::string trimAscii(const std::string& s) {
    size_t begin = 0;
    size_t end = s.size();
    while (begin < end && std::isspace(static_cast<unsigned char>(s[begin]))) ++begin;
    while (end > begin && std::isspace(static_cast<unsigned char>(s[end - 1]))) --end;
    return s.substr(begin, end - begin);
}

bool parseCsv(const std::string& text, CsvTable& out, std::string* error) {
    out = CsvTable{};
    std::vector<std::vector<std::string>> records;
    std::vector<std::string> record;
    std::string field;
    bool quoted = false;   // 当前字段是否由引号包裹（决定是否保留内部空白）
    bool inQuotes = false;
    bool atRecordStart = true;
    bool comment = false;
    size_t i = 0;
    const size_t n = text.size();
    if (n >= 3 && static_cast<unsigned char>(text[0]) == 0xEF
        && static_cast<unsigned char>(text[1]) == 0xBB
        && static_cast<unsigned char>(text[2]) == 0xBF)
        i = 3;  // UTF-8 BOM
    const auto endField = [&]() {
        record.push_back(quoted ? field : trimAscii(field));
        field.clear();
        quoted = false;
    };
    const auto endRecord = [&]() {
        bool blank = record.empty();
        if (!blank) {
            blank = true;
            for (const auto& f : record)
                if (!f.empty()) {
                    blank = false;
                    break;
                }
        }
        if (!blank) records.push_back(record);
        record.clear();
    };
    for (; i < n; ++i) {
        const char c = text[i];
        if (comment) {
            if (c == '\n') {
                comment = false;
                atRecordStart = true;
            }
            continue;
        }
        if (inQuotes) {
            if (c == '"') {
                if (i + 1 < n && text[i + 1] == '"') {
                    field.push_back('"');
                    ++i;
                } else {
                    inQuotes = false;
                }
            } else {
                field.push_back(c);
            }
            continue;
        }
        if (atRecordStart) {
            if (c == ' ' || c == '\t' || c == '\r' || c == '\n') continue;
            if (c == '#') {
                comment = true;
                continue;
            }
            atRecordStart = false;
        }
        if (c == '"' && field.empty() && !quoted) {
            inQuotes = true;
            quoted = true;
            continue;
        }
        if (c == ',') {
            endField();
            continue;
        }
        if (c == '\r') continue;
        if (c == '\n') {
            endField();
            endRecord();
            atRecordStart = true;
            continue;
        }
        field.push_back(c);
    }
    if (inQuotes) {
        if (error) *error = "unterminated quoted field";
        return false;
    }
    if (!field.empty() || !record.empty()) {
        endField();
        endRecord();
    }
    if (records.empty()) {
        if (error) *error = "empty csv";
        return false;
    }
    out.header = records.front();
    records.erase(records.begin());
    while (!out.header.empty() && out.header.back().empty()) out.header.pop_back();
    const size_t expected = out.header.size();
    for (auto& row : records) {
        while (row.size() > expected && row.back().empty()) row.pop_back();
        if (row.size() != expected) {
            spdlog::warn("config csv: row has {} columns, expected {}; row ignored", row.size(),
                         expected);
            continue;
        }
        out.rows.push_back(std::move(row));
    }
    records.clear();
    return true;
}

bool readCsvFile(const std::string& path, CsvTable& out, const char* kind) {
    std::ifstream ifs(path, std::ios::binary);
    if (!ifs.is_open()) {
        spdlog::warn("{} file '{}' not found", kind, path);
        return false;
    }
    std::ostringstream text;
    text << ifs.rdbuf();
    std::string error;
    if (!parseCsv(text.str(), out, &error)) {
        spdlog::warn("{} file '{}' parse failed: {}", kind, path, error);
        return false;
    }
    return true;
}

bool parseCsvDouble(const std::string& s, double& out) {
    if (s.empty()) return false;
    try {
        size_t pos = 0;
        out = std::stod(s, &pos);
        while (pos < s.size() && std::isspace(static_cast<unsigned char>(s[pos]))) ++pos;
        return pos == s.size() && std::isfinite(out);
    } catch (...) {
        return false;
    }
}

bool parseCsvInt(const std::string& s, int& out) {
    if (s.empty()) return false;
    try {
        size_t pos = 0;
        const long long value = std::stoll(s, &pos);
        while (pos < s.size() && std::isspace(static_cast<unsigned char>(s[pos]))) ++pos;
        if (pos != s.size() || value < std::numeric_limits<int>::min()
            || value > std::numeric_limits<int>::max())
            return false;
        out = static_cast<int>(value);
        return true;
    } catch (...) {
        return false;
    }
}

// 单行 CSV → JSON 记录（空单元格表示"该键缺省"，交回 jsonc/内置默认）。
Json csvRecordToJson(const CsvTable& table, const std::vector<std::string>& row,
                     const std::vector<CsvColumnSpec>& spec, const std::string& path,
                     size_t rowIndex) {
    Json obj = Json::object();
    const std::string where = path + " row " + std::to_string(rowIndex + 1);
    const auto get = [&](const std::string& name) -> const std::string& {
        return table.cell(row, table.columnIndex(name));
    };
    for (const auto& f : spec) {
        switch (f.type) {
            case CsvCell::String: {
                const std::string& value = get(f.column);
                if (!value.empty()) obj[f.key] = value;
                break;
            }
            case CsvCell::Number: {
                const std::string& value = get(f.column);
                if (value.empty()) break;
                double parsed = 0.0;
                if (!parseCsvDouble(value, parsed)) {
                    spdlog::warn("config csv {}: '{}' is not a finite number; key ignored", where,
                                 f.column);
                    break;
                }
                obj[f.key] = parsed;
                break;
            }
            case CsvCell::Integer: {
                const std::string& value = get(f.column);
                if (value.empty()) break;
                int parsed = 0;
                if (!parseCsvInt(value, parsed)) {
                    spdlog::warn("config csv {}: '{}' is not an integer; key ignored", where,
                                 f.column);
                    break;
                }
                obj[f.key] = parsed;
                break;
            }
            case CsvCell::StringList: {
                const std::string& value = get(f.column);
                if (value.empty()) break;
                Json list = Json::array();
                size_t begin = 0;
                while (begin <= value.size()) {
                    const size_t sep = value.find('|', begin);
                    const std::string part =
                        trimAscii(sep == std::string::npos ? value.substr(begin)
                                                           : value.substr(begin, sep - begin));
                    if (!part.empty()) list.push_back(part);
                    if (sep == std::string::npos) break;
                    begin = sep + 1;
                }
                if (!list.empty()) obj[f.key] = std::move(list);
                break;
            }
            case CsvCell::ColorRgb: {
                const std::string base(f.column);
                int channels[3] = {0, 0, 0};
                bool ok = true;
                for (int c = 0; c < 3; ++c) {
                    const std::string name = base + kColorChannelSuffix[c];
                    const std::string& value = get(name);
                    if (!parseCsvInt(value, channels[c]) || channels[c] < 0 || channels[c] > 255) {
                        spdlog::warn("config csv {}: '{}{}' must be an integer 0..255; key ignored",
                                     where, base, kColorChannelSuffix[c]);
                        ok = false;
                        break;
                    }
                }
                if (!ok) break;
                obj[f.key] = Json::array({channels[0], channels[1], channels[2]});
                break;
            }
        }
    }
    return obj;
}

// 连接键取字符串化值（units.type / factions.id / techs.id）。
std::string jsonRecordKey(const Json& record, const char* key) {
    if (!record.is_object() || !record.contains(key)) return std::string();
    const Json& value = record[key];
    if (value.is_string()) return value.get<std::string>();
    if (value.is_number_integer()) return std::to_string(value.get<long long>());
    if (value.is_number_unsigned()) return std::to_string(value.get<unsigned long long>());
    if (value.is_number_float()) return std::to_string(value.get<double>());
    return std::string();
}

// CSV 基记录 ⊕ jsonc 覆盖记录：CSV 决定顺序与基字段，jsonc 按连接键匹配后覆盖/补充；
// jsonc 中未匹配的记录追加到末尾（兼容"只在 jsonc 里新增一条"的旧写法）。
Json mergeCsvRecords(const Json& base, const Json& overlay, const char* key,
                     const std::string& kind, const std::string& baseName,
                     const std::string& overlayName) {
    if (!base.is_array()) return overlay.is_array() ? overlay : Json::array();
    if (!overlay.is_array()) return base;
    Json result = Json::array();
    std::vector<bool> used(overlay.size(), false);
    for (const auto& baseRecord : base) {
        if (!baseRecord.is_object()) continue;
        Json merged = baseRecord;
        const std::string recordKey = jsonRecordKey(baseRecord, key);
        if (!recordKey.empty()) {
            for (size_t j = 0; j < overlay.size(); ++j) {
                if (used[j] || !overlay[j].is_object()) continue;
                if (jsonRecordKey(overlay[j], key) != recordKey) continue;
                for (auto it = overlay[j].begin(); it != overlay[j].end(); ++it)
                    merged[it.key()] = it.value();  // jsonc 覆盖/补充 CSV 基字段
                used[j] = true;
                break;
            }
        }
        result.push_back(std::move(merged));
    }
    for (size_t j = 0; j < overlay.size(); ++j) {
        if (used[j] || !overlay[j].is_object()) continue;
        spdlog::warn("{}: record '{}' in {} has no CSV row in {}; appended", kind,
                     jsonRecordKey(overlay[j], key), overlayName, baseName);
        result.push_back(overlay[j]);
    }
    return result;
}

// 对 units/factions/tech/texts 四个分片应用 CSV 侧车；其它段直接通过。
// requireCsv = true（严格校验）时，CSV 缺失记为错误；loadFromFile 下仅告警并退化为 jsonc 独占。
bool applyCsvSidecarForSection(const std::string& section, Json& fragment,
                               const std::filesystem::path& dir, bool requireCsv,
                               std::string* err) {
    const char* csvFile = nullptr;
    const char* joinKey = nullptr;
    const char* arrayKey = nullptr;  // 空 = 段值本身即数组
    std::vector<CsvColumnSpec> columns;
    if (section == "units") {
        csvFile = "units.csv";
        joinKey = "type";
        arrayKey = "";
        columns = {{"type", "type", CsvCell::String},
                   {"cost", "cost", CsvCell::Number},
                   {"speedMult", "speedMult", CsvCell::Number},
                   {"sizeMult", "sizeMult", CsvCell::Number},
                   {"bounceMult", "bounceMult", CsvCell::Number},
                   {"visualRadius", "visualRadius", CsvCell::Number},
                   {"weapon", "weapon", CsvCell::String}};
    } else if (section == "buildings") {
        // 建筑（规格 §5.1）：CSV 提供 type 与全部单值列，jsonc 覆盖行为参数。
        // aiEnabled 在 CSV 里是 true/false 文本 → 用 String 列承载，解析时按 "true" 判真。
        csvFile = "buildings.csv";
        joinKey = "type";
        arrayKey = "";
        columns = {{"type", "type", CsvCell::String},
                   {"cost", "cost", CsvCell::Number},
                   {"scale", "scale", CsvCell::Number},
                   {"yOffset", "yOffset", CsvCell::Number},
                   {"aiEnabled", "aiEnabled", CsvCell::String},
                   {"aiPreference", "aiPreference", CsvCell::Number},
                   {"arrowRadius", "arrowRadius", CsvCell::Number}};
    } else if (section == "weapons") {
        // 武器 profile（buildings 规格 §5.4）：CSV 提供 id 与全部单值列，jsonc 为空覆盖层。
        csvFile = "weapons.csv";
        joinKey = "id";
        arrayKey = "";
        columns = {{"id", "id", CsvCell::String},
                   {"periodic", "periodic", CsvCell::String},
                   {"periodTicks", "periodTicks", CsvCell::Integer},
                   {"bulletSpeed", "bulletSpeed", CsvCell::Number},
                   {"bulletSpeedJitter", "bulletSpeedJitter", CsvCell::Number},
                   {"bulletCount", "bulletCount", CsvCell::Integer},
                   {"bulletLifespanTicks", "bulletLifespanTicks", CsvCell::Integer},
                   {"bulletSize", "bulletSize", CsvCell::Number},
                   {"bulletSpreadPIFrac", "bulletSpreadPIFrac", CsvCell::Number},
                   {"bulletSpreadJitterFrac", "bulletSpreadJitterFrac", CsvCell::Number}};
    } else if (section == "factions") {
        csvFile = "factions.csv";
        joinKey = "id";
        arrayKey = "";
        columns = {{"id", "id", CsvCell::Integer},
                   {"name", "name", CsvCell::String},
                   {"description", "description", CsvCell::String},
                   {"nameColors", "nameColors", CsvCell::StringList},
                   {"color", "color", CsvCell::ColorRgb},
                   {"secondary", "secondary", CsvCell::ColorRgb}};
    } else if (section == "tech") {
        csvFile = "techs.csv";
        joinKey = "id";
        arrayKey = "techs";
        columns = {{"id", "id", CsvCell::String},
                   {"name", "name", CsvCell::String}};
    } else if (section == "texts") {
        csvFile = "texts.csv";
        joinKey = "key";
        arrayKey = "";
        columns = {{"key", "key", CsvCell::String},
                   {"category", "category", CsvCell::String},
                   {"tag", "tag", CsvCell::String},
                   {"scope", "scope", CsvCell::String},
                   {"format", "format", CsvCell::String},
                   {"text", "text", CsvCell::String}};
    } else {
        return true;
    }

    const std::string csvPath = (dir / csvFile).string();
    CsvTable table;
    if (!readCsvFile(csvPath, table, "config csv")) {
        if (requireCsv) {
            if (err) *err = "cannot read config csv '" + csvPath + "'";
            return false;
        }
        return true;  // 无 CSV：该段由同目录 jsonc 独占（兼容旧单文件写法，不跨目录回退）
    }
    const std::string& usedCsv = csvPath;

    for (const auto& f : columns) {
        if (f.type == CsvCell::ColorRgb) {
            for (int c = 0; c < 3; ++c) {
                const std::string name = std::string(f.column) + kColorChannelSuffix[c];
                if (table.columnIndex(name) < 0)
                    spdlog::warn("config csv '{}': missing column '{}'", usedCsv, name);
            }
        } else if (table.columnIndex(f.column) < 0) {
            spdlog::warn("config csv '{}': missing column '{}'", usedCsv, f.column);
        }
    }

    Json base = Json::array();
    for (size_t r = 0; r < table.rows.size(); ++r)
        base.push_back(csvRecordToJson(table, table.rows[r], columns, usedCsv, r));

    Json overlay = Json::array();
    if (!arrayKey[0]) {
        if (fragment.contains(section) && fragment[section].is_array())
            overlay = fragment[section];
    } else if (fragment.contains(section) && fragment[section].is_object()
               && fragment[section].contains(arrayKey) && fragment[section][arrayKey].is_array()) {
        overlay = fragment[section][arrayKey];
    }

    Json merged = mergeCsvRecords(base, overlay, joinKey, section, usedCsv, "jsonc");
    if (!arrayKey[0]) {
        fragment[section] = std::move(merged);
    } else {
        if (!fragment.contains(section) || !fragment[section].is_object())
            fragment[section] = Json::object();
        fragment[section][arrayKey] = std::move(merged);
    }
    spdlog::info("config csv '{}': {} rows merged into '{}'", usedCsv, base.size(), section);
    return true;
}

int unitIndex(const std::string& name) {
    if (name == "normal") return static_cast<int>(ArmyType::normal);
    if (name == "vanguard") return static_cast<int>(ArmyType::vanguard);
    if (name == "pioneer") return static_cast<int>(ArmyType::pioneer);
    if (name == "laser") return static_cast<int>(ArmyType::laser);
    if (name == "bomb") return static_cast<int>(ArmyType::bomb);
    if (name == "mine") return static_cast<int>(ArmyType::mine);
    if (name == "pistol") return static_cast<int>(ArmyType::pistol);
    if (name == "shotgun") return static_cast<int>(ArmyType::shotgun);
    return -1;
}

std::string unitName(int idx) {
    switch (idx) {
        case static_cast<int>(ArmyType::normal): return "normal";
        case static_cast<int>(ArmyType::vanguard): return "vanguard";
        case static_cast<int>(ArmyType::pioneer): return "pioneer";
        case static_cast<int>(ArmyType::laser): return "laser";
        case static_cast<int>(ArmyType::bomb): return "bomb";
        case static_cast<int>(ArmyType::mine): return "mine";
        case static_cast<int>(ArmyType::pistol): return "pistol";
        case static_cast<int>(ArmyType::shotgun): return "shotgun";
        default: return "?";
    }
}

// 死亡特效名 ↔ 枚举的唯一映射在 core/GameDefs.h（建筑 onDestroy 与 units.deathEffect 共用）。
// 周期动作名 ↔ 枚举（武器 profile 与 units 共用）。
std::string periodicName(PeriodicAction p) {
    switch (p) {
        case PeriodicAction::firePistol: return "pistol";
        case PeriodicAction::fireShotgun: return "shotgun";
        case PeriodicAction::fireTurret: return "turret";
        case PeriodicAction::none: return "none";
    }
    return "none";
}
PeriodicAction periodicFromName(const std::string& s) {
    if (s == "pistol") return PeriodicAction::firePistol;
    if (s == "shotgun") return PeriodicAction::fireShotgun;
    return PeriodicAction::none;
}

// BuffType 枚举字符串映射是唯一入口 buffTypeName/buffTypeFromName（core/GameDefs.h，
// 2026-10 从本文件匿名命名空间上移，供统一文本表 key 与 Buff 文案渲染共用）。

// ---- 统一文本表类别注册表（.docs/文本系统扩展.md §4，2026-10）----
// category 决定 tag 允许集与 name 的唯一名字来源；加一个类别 = 这里加一条 + 补数据，
// 加载器/key 语法/CSV 侧车都不用动。
struct TextCategorySpec {
    const char* category;
    std::vector<std::string> tags;
};

const std::vector<TextCategorySpec>& textCategoryRegistry() {
    static const std::vector<TextCategorySpec> registry = {
        {"tech", {"desc", "detail", "effects"}},  // name = techs.jsonc 的 id
        {"buff", {"template"}},                   // name = BuffType 枚举名（kBuffTypeTable）
        {"unit", {"displayName"}},                // name = ArmyType 名 + 保留名 all
        {"building", {"displayName", "desc", "detail"}},  // name = BuildingType 配置名
        // 预留（文本系统扩展 §6）：行为/规则/界面的运行期词汇表尚未落地，先只校验 category 与
        // tag，名字域待对应系统（行为列表 / 规则系统 / ui 抽取）实现后收紧。
        {"behavior", {"template"}},
        {"rule", {"template"}},
        {"ui", {"text"}},
    };
    return registry;
}

const TextCategorySpec* textCategorySpec(const std::string& category) {
    for (const auto& spec : textCategoryRegistry())
        if (category == spec.category) return &spec;
    return nullptr;
}

// 该 category 下 name 是否来自其唯一名字来源（tech id / BuffType / ArmyType + 保留名 all）；
// 预留类别（behavior/rule/ui）名字域待定，一律放行。孤儿文案（无对应实体）在这里被拦下。
bool textNameKnown(const std::string& category, const std::string& name,
                   const std::vector<std::string>& techIds) {
    if (category == "tech") return std::find(techIds.begin(), techIds.end(), name) != techIds.end();
    if (category == "buff") {
        BuffType type;
        return buffTypeFromName(name, type);
    }
    if (category == "unit")
        // 保留名 all = param=-1（全兵种）时 {unit} 的默认显示名，见 .docs/文本系统扩展.md §4。
        return name == "all" || unitIndex(name) >= 0;
    if (category == "building") {
        BuildingType t{};
        return buildingTypeFromName(name, t);
    }
    return true;
}

void parseBuffDefs(const Json& owner, const char* key, std::vector<BuffDef>& out) {
    if (!owner.contains(key)) return;
    if (!owner[key].is_array()) {
        spdlog::warn("config key '{}' must be an array (got {}); ignored", key,
                     owner[key].type_name());
        return;
    }
    out.clear();
    for (const auto& bj : owner[key]) {
        if (!bj.is_object()) continue;
        BuffDef buff;
        const std::string typeName = getStr(bj, "type", "");
        if (!buffTypeFromName(typeName, buff.type)) {
            spdlog::warn("unknown buff type '{}'; buff skipped", typeName);
            continue;
        }
        if (bj.contains("param")) {
            if (bj["param"].is_number_integer()) {
                buff.param = bj["param"].get<int>();
            } else if (bj["param"].is_string()) {
                const std::string param = bj["param"].get<std::string>();
                if (param == "all") {
                    buff.param = -1;
                } else {
                    const int unit = unitIndex(param);
                    if (unit < 0) {
                        // 拼错的兵种名若回退 -1 会静默变成"全兵种"（危险放大），改为跳过并告警。
                        spdlog::warn("unknown buff param unit '{}'; buff skipped", param);
                        continue;
                    }
                    buff.param = unit;
                }
            } else {
                spdlog::warn("buff param has unsupported type ({}); treated as 'all'",
                             bj["param"].type_name());
            }
        }
        buff.magnitude = getNum(bj, "magnitude", buff.magnitude);
        out.push_back(buff);
    }
}

// 科技等级表（P8+）：levels = 数组的数组，每级一组效果（一级可多条，如"密集防御"）。
void parseBuffGroups(const Json& owner, const char* key, std::vector<std::vector<BuffDef>>& out) {
    if (!owner.contains(key)) return;
    if (!owner[key].is_array()) {
        spdlog::warn("config key '{}' must be an array of arrays (got {}); ignored", key,
                     owner[key].type_name());
        return;
    }
    out.clear();
    for (const auto& groupJson : owner[key]) {
        if (!groupJson.is_array()) {
            spdlog::warn("config key '{}' entry must be an array; ignored", key);
            continue;
        }
        std::vector<BuffDef> group;
        for (const auto& bj : groupJson) {
            if (!bj.is_object()) continue;
            BuffDef buff;
            const std::string typeName = getStr(bj, "type", "");
            if (!buffTypeFromName(typeName, buff.type)) {
                spdlog::warn("unknown buff type '{}'; buff skipped", typeName);
                continue;
            }
            if (bj.contains("param")) {
                if (bj["param"].is_number_integer()) {
                    buff.param = bj["param"].get<int>();
                } else if (bj["param"].is_string()) {
                    const std::string param = bj["param"].get<std::string>();
                    if (param == "all") {
                        buff.param = -1;
                    } else {
                        const int unit = unitIndex(param);
                        if (unit < 0) {
                            spdlog::warn("unknown buff param unit '{}'; buff skipped", param);
                            continue;
                        }
                        buff.param = unit;
                    }
                }
            }
            buff.magnitude = getNum(bj, "magnitude", buff.magnitude);
            group.push_back(buff);
        }
        out.push_back(std::move(group));
    }
}

void syncFactionLegacyFields(Config::Faction& faction) {
    faction.speedMultAll = 1.0;
    faction.seaMult = 1.0;
    faction.bounceMultAll = 1.0;
    faction.pioneerSpeedMult = 1.0;
    faction.extraLaserBeams = 0;
    faction.laserDurationMult = 1.0;
    faction.laserLengthMult = 1.0;
    faction.bombRadiusBonus = 0.0;
    faction.mineTriggerBombRadiusBonus = 0.0;
    faction.freeArmyChance = 0.0;
    for (const auto& buff : faction.buffs) {
        // 汇总语义与 sim/Buff.cpp 的 computeMods 保持一致（2026-09 修复 M6）：
        // 加算类累加（初值 1.0/0），乘算类连乘（初值 1.0），条数类累加。
        switch (buff.type) {
            case BuffType::UnitSpeedAdd:
                if (buff.param < 0) faction.speedMultAll += buff.magnitude;
                else if (buff.param == static_cast<int>(ArmyType::pioneer))
                    faction.pioneerSpeedMult += buff.magnitude;
                break;
            case BuffType::SeaChanceMult: faction.seaMult *= buff.magnitude; break;
            case BuffType::BounceChanceMult: faction.bounceMultAll *= buff.magnitude; break;
            case BuffType::LaserExtraBeams:
                faction.extraLaserBeams += static_cast<int>(buff.magnitude);
                break;
            case BuffType::LaserDurationAdd: faction.laserDurationMult += buff.magnitude; break;
            case BuffType::LaserLengthAdd: faction.laserLengthMult += buff.magnitude; break;
            case BuffType::BombExplosionRadiusAdd:
                faction.bombRadiusBonus += buff.magnitude;
                break;
            case BuffType::MineExplosionRadiusAdd:
                faction.mineTriggerBombRadiusBonus += buff.magnitude;
                break;
            case BuffType::FreeArmyChance: faction.freeArmyChance += buff.magnitude; break;
            default: break;
        }
    }
}

// 掩码 → 允许的基础格编号（升序），供 toJson 输出 anchorBases 数组。
std::vector<int> anchorMaskToBases(std::uint32_t v) {
    std::vector<int> bases;
    for (int b = 0; b < 32; ++b)
        if ((v >> b) & 1u) bases.push_back(b);
    return bases;
}

// 解析单个密铺的等级/形状集（data/city_shapes.jsonc 与 config.jsonc 的
// city.shapes/hex/tri/tilings 共用；shapes[].level → shapeLevelIndex 容差匹配推导）。
void parseTilingSetJson(const Json& sub, Config::City::TilingSet& set) {
    if (sub.contains("levels") && sub["levels"].is_array()) {
        set.levels.clear();
        for (const auto& l : sub["levels"])
            if (l.is_number()) set.levels.push_back(l.get<double>());
    }
    set.shapes.clear();
    set.shapeLevelIndex.clear();
    // baseGroups：几何完全一致的基础格归组（组名任意，仅在本密铺内有效）。
    // 形状的 anchorBases 引用组名（或直接写基础格编号），运行时展开为位掩码。
    std::map<std::string, std::uint32_t> baseGroups;
    if (sub.contains("baseGroups") && sub["baseGroups"].is_object()) {
        for (auto it = sub["baseGroups"].begin(); it != sub["baseGroups"].end(); ++it) {
            std::uint32_t m = 0;
            if (it.value().is_array()) {
                for (const auto& bv : it.value()) {
                    if (!bv.is_number()) continue;
                    const int b = bv.get<int>();
                    if (b >= 0 && b < 32) m |= (1u << b);
                }
            }
            baseGroups[it.key()] = m;
        }
    }
    if (sub.contains("shapes") && sub["shapes"].is_array()) {
        for (const auto& s : sub["shapes"]) {
            if (!s.is_object()) continue;
            if (getBool(s, "disabled", false)) continue;  // disabled: true → 读入时忽略该形状
            const double lv = getNum(s, "level", -1.0);
            const int idx = set.levelIndex(lv);
            if (idx < 0 || !s.contains("cells") || !s["cells"].is_array()) continue;
            Config::City::Shape sh;
            if (s.contains("anchorBases") && s["anchorBases"].is_array()) {
                for (const auto& entry : s["anchorBases"]) {
                    if (entry.is_string()) {
                        const auto git = baseGroups.find(entry.get<std::string>());
                        if (git != baseGroups.end()) {
                            sh.anchorBaseMask |= git->second;
                        } else {
                            spdlog::warn("city shapes: unknown anchorBases group '{}' (ignored)",
                                         entry.get<std::string>());
                        }
                    } else if (entry.is_number()) {
                        const int b = entry.get<int>();
                        if (b >= 0 && b < 32) sh.anchorBaseMask |= (1u << b);
                    }
                }
            }
            for (const auto& cl : s["cells"]) {
                if (!cl.is_array() || cl.size() < 2 || !cl[0].is_number() || !cl[1].is_number())
                    continue;
                sh.cells.push_back({cl[0].get<double>(), cl[1].get<double>()});
            }
            set.shapes.push_back(std::move(sh));
            set.shapeLevelIndex.push_back(idx);
        }
    }
    // 贴图等级显式映射（可选；空或缺省 = lround 推导）。
    set.iconLevels.clear();
    if (sub.contains("iconLevels") && sub["iconLevels"].is_array()) {
        for (const auto& iv : sub["iconLevels"])
            if (iv.is_number()) set.iconLevels.push_back(iv.get<int>());
    }
}

// 加载 data/city_shapes.jsonc：全部密铺（square/hex/tri + 半正/Laves）的城市形状表
//（键 = tilingName，如 "square"、"hex"、"arch_3464"）。文件缺失/损坏时保留代码内置兜底，
// 仅记警告不阻断。全密铺统一写入 sets[枚举值]，无具名分支。
void loadCityShapesFile(Config::City& c) {
    Json root;
    if (!readAssetWithDefault(kCityShapesPath, root, "city shapes")) return;
    if (!root.is_object()) return;
    for (auto it = root.begin(); it != root.end(); ++it) {
        const TilingType tt = tilingFromName(it.key());
        const int idx = static_cast<int>(tt);
        if (idx < 0 || idx >= kTilingTypeCount) continue;
        if (!it.value().is_object()) continue;
        parseTilingSetJson(it.value(), c.sets[static_cast<size_t>(idx)]);
    }
}

// 内置默认城市表（P13 + P12）：等级/形状按密铺。
// ShapeCell 偏移语义（Config.h 注）：全部为相对锚格中心的**世界单位偏移**
// （方/六/三/半正/Laves 统一；不同朝向由形状表显式定义）。
void initDefaultCity(Config::City& c) {
    using Shape = Config::City::Shape;
    using ShapeCell = Config::City::ShapeCell;
    const auto sq = [](int w, int h, int x0 = 0, int y0 = 0) {
        Shape sh;
        for (int dy = 0; dy < h; ++dy)
            for (int dx = 0; dx < w; ++dx)
                sh.cells.push_back(ShapeCell{static_cast<double>(x0 + dx),
                                             static_cast<double>(y0 + dy)});
        return sh;
    };
    const auto hx = [](std::initializer_list<ShapeCell> list) {
        Shape sh;
        sh.cells.assign(list.begin(), list.end());
        return sh;
    };
    const auto tr = [](std::initializer_list<ShapeCell> list) {
        Shape sh;
        sh.cells.assign(list.begin(), list.end());
        return sh;
    };
    // 正方形：大形状围绕锚点展开，与外置形状表保持一致。
    c.sets[0].levels = {1, 2, 4, 6, 9};
    c.sets[0].shapes = {sq(1, 1), sq(1, 2), sq(2, 2), sq(2, 3, 0, -1),
                       sq(3, 3, -1, -1)};
    // 六边形：1/3/4/6/7/9（U 偏移已由旧轴向表换算，P12 §3.2 定稿；锚 = (0,0)）。
    c.sets[1].levels = {1, 3, 4, 6, 7, 9};
    c.sets[1].shapes = {
        hx({{0.0, 0.0}}),
        hx({{0.0, 0.0}, {-0.5372849659117709, -0.9306048591020997},
            {0.5372849659117709, -0.9306048591020997}}),
        hx({{0.0, 0.0}, {-0.5372849659117709, -0.9306048591020997},
            {0.5372849659117709, -0.9306048591020997}, {0.0, -1.8612097182041993}}),
        hx({{0.0, 0.0}, {-0.5372849659117709, -0.9306048591020997},
            {0.5372849659117709, -0.9306048591020997}, {0.0, -1.8612097182041993},
            {-1.0745699318235418, -1.8612097182041993}, {1.0745699318235418, -1.8612097182041993}}),
        hx({{0.0, 0.0}, {1.0745699318235418, 0.0}, {-1.0745699318235418, 0.0},
            {0.5372849659117709, 0.9306048591020997}, {-0.5372849659117709, -0.9306048591020997},
            {0.5372849659117709, -0.9306048591020997}, {-0.5372849659117709, 0.9306048591020997}}),
        hx({{0.0, 0.0}, {1.0745699318235418, 0.0}, {-1.0745699318235418, 0.0},
            {0.5372849659117709, 0.9306048591020997}, {-0.5372849659117709, -0.9306048591020997},
            {0.5372849659117709, -0.9306048591020997}, {-0.5372849659117709, 0.9306048591020997},
            {0.0, 1.8612097182041993}, {0.0, -1.8612097182041993}}),
    };
    // 三角形：1/2/4/6/8（U 偏移以 kTriSide/kTriAlt 换算；各朝向由形状表显式列出）。
    // 语义（用户 2026-08 定稿）：
    //   L1 = 1 格（不限锚点方向）
    //   L2/L4/L6/L8 = 以正三角基础格为锚；不在运行时生成镜像方向
    c.sets[2].levels = {1, 2, 4, 6, 8};
    c.sets[2].shapes = {
        tr({{0.0, 0.0}}),  // L1
        // L2：正格 + 同列下方反格（共水平底边 y = r·h；偏移 (0, −2h/3)）
        tr({{0.0, 0.0}, {0.0, -0.8773826753016616}}),
        // L4：正大三角 [0,2b]×[0,2h] = 正(i,r) + 正(i+1,r) + 反(i,r) + 正(i,r+1)
        tr({{0.0, 0.0}, {1.5196713713031924, 0.0}, {0.7598356856515962, 0.4386913376508308},
               {0.7598356856515962, 1.3160740129524924}}),
        // L6：6 格正六边形（中心 = 锚上尖顶点；左右顶点、上下平边）
        tr({{0.0, 0.0}, {0.0, 1.7547653506033232}, {0.7598356856515962, 1.3160740129524924},
               {-0.7598356856515962, 1.3160740129524924}, {-0.7598356856515962, 0.4386913376508308},
               {0.7598356856515962, 0.4386913376508308}}),
        // L8：L6 + 顶上正 (0, 2h) + 底下反 (0, −2h/3)（紧贴六边形下平边的同列下方反格）
        tr({{0.0, 0.0}, {0.0, 1.7547653506033232}, {0.7598356856515962, 1.3160740129524924},
            {-0.7598356856515962, 1.3160740129524924}, {-0.7598356856515962, 0.4386913376508308},
            {0.7598356856515962, 0.4386913376508308}, {0.0, 2.6321480259049848},
            {0.0, -0.8773826753016616}}),
    };
    for (std::size_t i = 1; i < c.sets[2].shapes.size(); ++i)
        c.sets[2].shapes[i].anchorBaseMask = (1u << 0) | (1u << 2);
    // 2026-08-16：先给 1 级城（单格）兜底占位；下面每个已接入几何的密铺都会
    // 用完整等级形状表整体覆盖（开发思路.txt 没提 1 级城的密铺不会被覆盖成 1 级）。
    {
        const auto single = [] {
            Shape sh;
            sh.cells.push_back(ShapeCell{0.0, 0.0});
            return sh;
        };
        for (const TilingType t :
             {TilingType::Arch33336, TilingType::Arch33434, TilingType::Arch3464,
              TilingType::Arch3636, TilingType::Arch31212, TilingType::Arch4612,
              TilingType::Arch488, TilingType::Laves3636, TilingType::Laves31212,
              TilingType::Laves4612, TilingType::Laves488, TilingType::Laves33434,
              TilingType::Laves33336, TilingType::Laves3464}) {
            auto& set = c.sets[static_cast<size_t>(static_cast<int>(t))];
            set.levels = {1.0};
            set.shapes = {single()};
        }
        // 完整城市形状表已外置到 data/city_shapes.jsonc（2026-08-26；由
        // tools/gen_city_shapes_json.py 生成，改表可重跑该工具或直接编辑 JSON）。
        // 文件缺失/损坏时保留上面的兜底（仅记警告，不阻断）。
        loadCityShapesFile(c);
    }
    // 同步 shapeLevelIndex（默认每个 level 一个形状；未来同级多变体时手动调整）。
    // 全密铺统一：遍历 sets（含 square/hex/tri），无具名分支。
    const auto syncShapeLevels = [](Config::City::TilingSet& s) {
        if (!s.shapeLevelIndex.empty()) return;
        s.shapeLevelIndex.clear();
        for (int i = 0; i < static_cast<int>(s.shapes.size()); ++i)
            s.shapeLevelIndex.push_back(i);
    };
    for (auto& s : c.sets)
        if (!s.shapes.empty() && s.shapeLevelIndex.empty()) syncShapeLevels(s);
}

// 内置默认势力表（0..8，下标即 id），与翻新计划 §2.7/§2.8 一致。
// 内置武器 profile 表（id 与 ArmyType 同名同序）。数值 = P9 时代 Config::Unit 的射弹字段**逐位一致**
// （规格 §5.4 第一步：纯重构、行为不变）；units.csv/jsonc 只保留 weapon 引用列。
// 注意：这几个数值必须与 `data/weapons.csv` 的 pistol/shotgun 行保持一致 —— 曾因重构时误当"速度倍率"
// 把周期减半、速度加倍（用户报"手枪射击间隔远短于旧版"），语义基线与 `运行说明.md` 射弹一节为红线。
void initDefaultWeaponsImpl(std::vector<Config::Weapon>& v) {
    v.clear();
    v.resize(static_cast<std::size_t>(kArmyTypeCount));
    const auto set = [&v](int i, Config::Weapon w) { v[static_cast<std::size_t>(i)] = std::move(w); };
    // 非发射兵种：空 profile（periodic = none）。
    for (int i = 0; i < kArmyTypeCount; ++i) {
        Config::Weapon w;
        w.id = unitName(i);
        set(i, std::move(w));
    }
    {
        Config::Weapon w;
        w.id = unitName(static_cast<int>(ArmyType::pistol));
        w.periodic = PeriodicAction::firePistol;
        w.periodTicks = 240;
        w.bulletSpeed = 0.25;
        w.bulletSpeedJitter = 0.0;
        w.bulletCount = 1;
        w.bulletLifespanTicks = 180;
        w.bulletSize = 0.3;
        w.bulletSpreadPIFrac = 0.0;
        w.bulletSpreadJitterFrac = 0.3;
        set(static_cast<int>(ArmyType::pistol), std::move(w));
    }
    {
        Config::Weapon w;
        w.id = unitName(static_cast<int>(ArmyType::shotgun));
        w.periodic = PeriodicAction::fireShotgun;
        w.periodTicks = 360;
        w.bulletSpeed = 1.0 / 6.0;
        w.bulletSpeedJitter = 0.2 / 6.0;
        w.bulletCount = 3;
        w.bulletLifespanTicks = 120;
        w.bulletSize = 0.3;
        w.bulletSpreadPIFrac = 2.0 / 9.0;
        w.bulletSpreadJitterFrac = 0.3;
        set(static_cast<int>(ArmyType::shotgun), std::move(w));
    }
}

void initDefaultFactionsImpl(std::vector<Config::Faction>& v) {    v.clear();
    v.resize(static_cast<std::size_t>(kFactionTotal));

    auto& neutral = v[0];
    neutral.id = 0;
    neutral.name = "中立";
    neutral.nameColors = {"primary"};
    // 双色系统（⑫）：中立灰占位 = 深灰主色 + 浅灰副色（用户定夺）。
    neutral.color = {96, 96, 96};
    neutral.secondary = {191, 191, 191};

    auto& red = v[1];
    red.id = 1;
    red.name = "红";
    red.nameColors = {"primary"};
    red.color = {255, 0, 0};
    red.unitPreference[0] = 2.0;  // 普通兵偏好 2（用户定夺 2026-08-08）

    auto& yellow = v[2];
    yellow.id = 2;
    yellow.name = "黄";
    yellow.nameColors = {"primary"};
    yellow.color = {255, 255, 0};
    yellow.unitPreference[3] = 1.5;  // 激光
    yellow.unitPreference[4] = 1.5;  // 炸弹
    yellow.unitPreference[5] = 1.5;  // 地雷

    auto& cyan = v[3];
    cyan.id = 3;
    cyan.name = "青";
    cyan.nameColors = {"primary"};
    cyan.color = {0, 255, 255};
    cyan.unitPreference[1] = 3.0;  // 先锋（特色）
    cyan.buffs = {{BuffType::UnitSpeedAdd, -1, 0.5},
                  {BuffType::SeaChanceMult, -1, 0.666}};

    auto& blue = v[4];
    blue.id = 4;
    blue.name = "蓝";
    blue.nameColors = {"primary"};
    blue.color = {0, 85, 255};
    blue.unitPreference[2] = 3.0;  // 开拓（特色）
    blue.unitPreference[1] = 1.5;  // 先锋（用户增注）
    blue.buffs = {{BuffType::BounceChanceMult, -1, 0.6},
                  {BuffType::UnitSpeedAdd, static_cast<int>(ArmyType::pioneer), 1.0}};

    auto& green = v[5];
    green.id = 5;
    green.name = "绿";
    green.nameColors = {"primary"};
    green.color = {0, 255, 0};
    green.unitPreference[3] = 3.0;  // 激光（特色）
    green.buffs = {{BuffType::LaserExtraBeams, -1, 2.0},
                   {BuffType::LaserDurationAdd, -1, 0.5},
                   {BuffType::LaserLengthAdd, -1, 0.5}};

    auto& orange = v[6];
    orange.id = 6;
    orange.name = "橙";
    orange.nameColors = {"primary"};
    orange.color = {255, 127, 0};
    orange.unitPreference[4] = 3.0;  // 炸弹（特色）
    orange.buffs = {{BuffType::BombExplosionRadiusAdd, static_cast<int>(ArmyType::bomb), 0.7}};

    auto& purple = v[7];
    purple.id = 7;
    purple.name = "紫";
    purple.nameColors = {"primary"};
    purple.color = {127, 0, 255};
    purple.unitPreference[5] = 3.0;  // 地雷（特色）
    purple.buffs = {{BuffType::MineExplosionRadiusAdd, static_cast<int>(ArmyType::mine), 0.3}};

    auto& magenta = v[8];
    magenta.id = 8;
    magenta.name = "品红";
    magenta.nameColors = {"primary", "primary"};
    magenta.color = {255, 0, 255};
    magenta.buffs = {{BuffType::FreeArmyChance, static_cast<int>(ArmyType::normal), 0.6}};
    for (auto& faction : v) syncFactionLegacyFields(faction);
}

}  // namespace

// ---- 统一文本表查询（data/texts.csv，2026-10）----
// 唯一入口：科技 desc/detail、buff 文案模板、兵种显示名都经此取文案。线性扫描（n ~ 百条）。
const Config::TextEntry* Config::textEntry(const std::string& key) const {
    for (const auto& entry : texts)
        if (entry.key == key) return &entry;
    return nullptr;
}

const std::string* Config::text(const std::string& key) const {
    const TextEntry* entry = textEntry(key);
    return entry ? &entry->text : nullptr;
}

std::string Config::unitDisplayName(int unitType) const {
    if (unitType >= 0 && unitType < kArmyTypeCount) {
        const std::string key = "unit." + unitName(unitType) + ".displayName";
        if (const std::string* value = text(key)) return *value;
    }
    return unitName(unitType);
}

std::string Config::unitAllDisplayName() const {
    const std::string* value = text("unit.all.displayName");
    return value ? *value : std::string();
}

// 带 scope 的文本查找：level>0 时先试级专用 key，再回退通用 key（文本系统扩展 §2）。
std::string Config::techText(const std::string& techId, const char* tag, int level) const {
    if (level > 0) {
        const std::string scoped =
            "tech." + techId + "." + tag + "." + std::to_string(level);
        if (const std::string* value = text(scoped)) return *value;
    }
    const std::string* value = text("tech." + techId + "." + tag);
    return value ? *value : std::string();
}

std::string Config::techDesc(const std::string& techId, int level) const {
    return techText(techId, "desc", level);
}

std::string Config::techDetail(const std::string& techId, int level) const {
    return techText(techId, "detail", level);
}

std::optional<std::string> Config::techEffects(const std::string& techId, int level,
                                               const TextVars& vars) const {
    const TextEntry* entry = nullptr;
    if (level > 0)
        entry = textEntry("tech." + techId + ".effects." + std::to_string(level));
    if (entry == nullptr) entry = textEntry("tech." + techId + ".effects");
    if (entry == nullptr) return std::nullopt;
    std::string error;
    std::string rendered = renderTemplate(entry->text, vars, *this, &error);
    if (!error.empty()) spdlog::warn("texts key '{}': {}", entry->key, error);
    return rendered;
}

// ---- 键名校验（2026-08 工程改进）----
// 缺键回退默认是设计，但**打错的键名**同样静默回退——平衡性全在 config.jsonc，
// 一个 typo 就是"改了没生效"且毫无提示。以下在解析后整树校验：
// 已知键集合外的键 → spdlog::warn（不阻断；'_' 前缀键如 _comment 视为注释，不告警）。
// 维护：每增删 config 键，须同步更新下方列表与 toJson（键严格对称，单测往返锁定）。
namespace {

void warnUnknownKeys(const Json& obj, const std::vector<std::string>& known,
                     const std::string& path) {
    if (!obj.is_object()) return;
    for (auto it = obj.begin(); it != obj.end(); ++it) {
        const std::string& k = it.key();
        if (!k.empty() && k[0] == '_') continue;  // _comment 等注释键
        if (std::find(known.begin(), known.end(), k) == known.end())
            spdlog::warn("config: unknown key '{}' under '{}' (ignored; typo?)", k, path);
    }
}

void validateConfigKeys(const Json& root) {
    using V = std::vector<std::string>;
    // 顶层。
    warnUnknownKeys(root,
                    {"map", "army", "sea", "terrain", "units", "weapons", "buildings",
                     "buildingsCfg", "factions", "effect", "projectile", "economy", "city",
                     "capital", "sim", "render", "ui", "tech", "river", "allyGate", "texts"},
                    "<root>");
    // texts：统一文本表条目（数组，2026-10）。
    if (root.contains("texts") && root["texts"].is_array()) {
        int ti = 0;
        for (const auto& entry : root["texts"])
            warnUnknownKeys(entry, {"key", "category", "tag", "scope", "format", "text"},
                            "texts[" + std::to_string(ti++) + "]");
    }
    // 对象取值辅助（不存在/非对象 → 空对象，warnUnknownKeys 自动跳过）。
    auto obj = [&root](const char* name) -> const Json& {
        static const Json kEmpty = Json::object();
        return (root.contains(name) && root[name].is_object()) ? root[name] : kEmpty;
    };
    auto child = [](const Json& parent, const char* name) -> const Json& {
        static const Json kEmpty = Json::object();
        return (parent.contains(name) && parent[name].is_object()) ? parent[name] : kEmpty;
    };
    // 纯键值段。
    // P1.1（2026-08）：map.file/width/height 已移除（地图在菜单选择）；键表不再列出，
    // 出现即视为未知键告警。
    warnUnknownKeys(obj("map"),
                    {"blockSize", "panelWidth", "capitalMinDistance", "cityTerrainWeight",
                     "noiseGen", "mountainGen", "swampGen", "forceCoastRangeMultiplier",
                     "forceCoastStrengthMultiplier", "tiling"},
                    "map");
    warnUnknownKeys(child(obj("map"), "cityTerrainWeight"), {"land", "mountain", "swamp"},
                    "map.cityTerrainWeight");
    warnUnknownKeys(child(obj("map"), "noiseGen"),
                    {"featureCount", "octaves", "lacunarity", "gain"}, "map.noiseGen");
    warnUnknownKeys(child(obj("map"), "mountainGen"),
                    {"ridgeWeight", "ridgeSmoothPasses"}, "map.mountainGen");
    warnUnknownKeys(child(obj("map"), "swampGen"),
                    {"riverWeight", "seaWeight", "lowWeight", "flatWeight", "mountainWeight",
                     "riverRangeU", "seaRangeU", "mountainRangeU", "slopeScale", "patchScale", "environmentWeight"},
                    "map.swampGen");
    warnUnknownKeys(obj("army"), {"baseSpeed", "baseSize", "bounceJitterRangeRad", "spawnAngleStep"},
                    "army");
    warnUnknownKeys(obj("sea"),
                    {"initialGoSeaProbability", "goSeaIncrease", "goSeaChanceConst",
                     "goSeaChanceDenominator", "seaSpeedMult"},
                    "sea");
    warnUnknownKeys(obj("terrain"), {"mountain", "swamp"}, "terrain");
    warnUnknownKeys(child(obj("terrain"), "mountain"),
                    {"enterChance", "speedMult", "projectileLifespanCostMult"},
                    "terrain.mountain");
    warnUnknownKeys(child(obj("terrain"), "swamp"),
                    {"speedMultFast", "speedMultSlow", "speedThresholdMult"},
                    "terrain.swamp");
    warnUnknownKeys(obj("projectile"), {"drawSize"}, "projectile");
    warnUnknownKeys(obj("economy"),
                    {"initialEconomy", "perLandIncome", "cityBaseMult", "capitalBase"}, "economy");
    warnUnknownKeys(obj("capital"), {"relocationDelayTicks"}, "capital");
    warnUnknownKeys(obj("sim"), {"tickRate", "maxArmyGuard"}, "sim");
    warnUnknownKeys(obj("ui"), {"messageMaxShown"}, "ui");
    // effect 嵌套。
    const Json& eff = obj("effect");
    warnUnknownKeys(eff, {"bomb", "mine", "laser"}, "effect");
    warnUnknownKeys(child(eff, "bomb"),
                    {"lifetimeTicks", "conquerEveryTicks", "expansionRate", "baseRadius"},
                    "effect.bomb");
    warnUnknownKeys(child(eff, "mine"),
                    {"radius", "armTicks", "checkEveryTicks", "timeoutTicks", "triggerRadius",
                     "triggerBombRadius"},
                    "effect.mine");
    warnUnknownKeys(child(eff, "laser"),
                    {"durationTicks", "length", "extendPerTick", "killExtraRadius",
                     "beamSpreadPIFrac"},
                    "effect.laser");
    // render 嵌套。
    const Json& ren = obj("render");
    warnUnknownKeys(ren,
                     {"windowWidth", "windowHeight", "armyDrawSize", "city", "capital", "tile",
                      "mountain", "swamp", "sea", "player", "river", "building"},
                    "render");
    warnUnknownKeys(child(ren, "mountain"),
                    {"sourceWidth", "sourceHeight", "strokeWidthPx", "areaReference", "colorDarken",
                     "segments"},
                    "render.mountain");
    warnUnknownKeys(child(ren, "swamp"),
                    {"amplitudeU", "periodU", "spacingU", "strokeWidthU", "colorDarken",
                     "minCellPx", "samplesPerPeriod", "maxLinesPerCell"},
                    "render.swamp");
    warnUnknownKeys(child(ren, "sea"),
                    {"amplitudeU", "periodU", "spacingU", "strokeWidthU", "color",
                     "phaseAmplitudeRad", "phaseFrequencyPerTick", "phaseOffsetRad",
                     "bobAmplitudeU", "bobFrequencyPerTick", "bobPhaseRad",
                     "lengthMinU", "lengthMaxU", "gapU", "rowJitterU", "endFadeU",
                     "opacityMin", "opacityMax", "phaseOffsetJitterRad",
                     "bobPhaseJitterRad", "minCellPx", "samplesPerPeriod"},
                    "render.sea");
    warnUnknownKeys(child(ren, "city"),
                    {"lineMinCellPx", "lineThickness", "lineDarken", "iconDarken", "mix", "spawnArrow"},
                    "render.city");
    warnUnknownKeys(child(child(ren, "city"), "mix"),
                    {"primary", "secondary", "black"},
                    "render.city.mix");
    warnUnknownKeys(child(child(ren, "city"), "spawnArrow"),
                    {"primary", "secondary", "black", "areaDivisor"},
                    "render.city.spawnArrow");
    warnUnknownKeys(child(ren, "tile"),
                    {"primary", "secondary", "white", "variation"},
                    "render.tile");
    warnUnknownKeys(child(ren, "capital"),
                    {"minIconSizePx", "lineThickness", "designatedAlpha"},
                    "render.capital");
    warnUnknownKeys(child(ren, "player"),
                    {"hoverCityRadius", "markerAlpha", "markerRotateSpeed", "markerRingMargin",
                     "markerArrowGap"},
                    "render.player");
    warnUnknownKeys(child(ren, "river"), {"widthU", "color", "minPx", "minCellPx"},
                     "render.river");
    warnUnknownKeys(child(ren, "building"), {"ghostAlpha", "dir"}, "render.building");
    warnUnknownKeys(child(obj("river"), "gen"),
                    {"gradientWeight", "flowDownhill", "mouthWeight", "gmin", "gmax",
                     "gradientSmoothScale", "mountainSourceWeight", "maxStepsPerRiver", "sourceRetryPerRiver"},
                    "river.gen");
    warnUnknownKeys(obj("river"), {"crossChance", "crossAngleJitterRad", "gen"}, "river");
    warnUnknownKeys(obj("allyGate"), {"leakPerCell", "tolerancePerCell", "alarmThreshold"},
                    "allyGate");
    // city（顶层，P13 城市系统 + P12 按密铺形状表）。
    const Json& cityJ = obj("city");
    warnUnknownKeys(cityJ, {"levelIncomeExponent", "levelRankExponent", "shapes", "hex", "tri",
                            "tilings"},
                    "city");
    // P1.2：city.shapes 已改为泛化 cells 格式，旧 w/h / anchorBaseMask 不再兼容。
    const V kShapeKeys = {"level", "anchorBases", "cells", "disabled"};
    const V kHexTriShapeKeys = {"level", "anchorBases", "cells", "disabled"};
    // 数组段（units / factions 在根；city.shapes 在 city 下）。unitPreference 键为动态
    // 兵种名（normal/vanguard/…）→ 列在已知集合里自然跳过动态校验。
    const V kUnitKeys = {"type",          "cost",              "speedMult",
                         "sizeMult",      "bounceMult",        "visualRadius",
                         "mountainEnterMult", "mountainNoSlow", "deathEffect",
                         "weapon",        "riverCrossMult"};
    const V kWeaponKeys = {"id", "periodic", "periodTicks", "bulletSpeed",
                           "bulletSpeedJitter", "bulletCount", "bulletLifespanTicks",
                           "bulletSize", "bulletSpreadPIFrac", "bulletSpreadJitterFrac"};
    const V kBuildingKeys = {"type", "cost", "scale", "yOffset", "aiEnabled", "aiPreference",
                             "arrowRadius", "needsFacing", "requiresCoastal", "turnToFacing",
                             "weapon", "onDestroy", "placement"};
    const V kFactionKeys = {"id", "name", "description", "nameColors", "color", "secondary",
                            "unitPreference", "buffs"};
    const V kTechKeys = {"id", "name", "levels", "preferenceUnits"};
    const V kLevelKeys = {"type", "param", "magnitude"};
    auto arrayOf = [&root](const char* name) -> const Json& {
        static const Json kEmpty = Json::array();
        return (root.contains(name) && root[name].is_array()) ? root[name] : kEmpty;
    };
    int idx = 0;
    for (const auto& u : arrayOf("units"))
        warnUnknownKeys(u, kUnitKeys, "units[" + std::to_string(idx++) + "]");
    idx = 0;
    for (const auto& w : arrayOf("weapons"))
        warnUnknownKeys(w, kWeaponKeys, "weapons[" + std::to_string(idx++) + "]");
    idx = 0;
    for (const auto& b : arrayOf("buildings"))
        warnUnknownKeys(b, kBuildingKeys, "buildings[" + std::to_string(idx++) + "]");
    warnUnknownKeys(obj("buildingsCfg"),
                    {"queueLimit", "placementSampleCount", "facingSampleCount",
                     "directionSimDistance"},
                    "buildingsCfg");
    idx = 0;
    for (const auto& f : arrayOf("factions")) {
        warnUnknownKeys(f, kFactionKeys, "factions[" + std::to_string(idx++) + "]");
        if (f.is_object() && f.contains("buffs") && f["buffs"].is_array()) {
            int bi = 0;
            for (const auto& b : f["buffs"])
                warnUnknownKeys(b, kLevelKeys, "factions[" + std::to_string(idx - 1)
                                                 + "].buffs[" + std::to_string(bi++) + "]");
        }
    }
    idx = 0;
    if (cityJ.contains("shapes") && cityJ["shapes"].is_array()) {
        for (const auto& s : cityJ["shapes"])
            warnUnknownKeys(s, kShapeKeys, "city.shapes[" + std::to_string(idx++) + "]");
    }
    idx = 0;
    if (cityJ.contains("hex") && cityJ["hex"].is_object()) {
        warnUnknownKeys(cityJ["hex"], {"levels", "shapes", "baseGroups", "iconLevels"}, "city.hex");
        if (cityJ["hex"].contains("shapes") && cityJ["hex"]["shapes"].is_array()) {
            for (const auto& s : cityJ["hex"]["shapes"])
                warnUnknownKeys(s, kHexTriShapeKeys, "city.hex.shapes[" + std::to_string(idx++) + "]");
        }
    }
    idx = 0;
    if (cityJ.contains("tri") && cityJ["tri"].is_object()) {
        warnUnknownKeys(cityJ["tri"], {"levels", "shapes", "baseGroups", "iconLevels"}, "city.tri");
        if (cityJ["tri"].contains("shapes") && cityJ["tri"]["shapes"].is_array()) {
            for (const auto& s : cityJ["tri"]["shapes"])
                warnUnknownKeys(s, kHexTriShapeKeys, "city.tri.shapes[" + std::to_string(idx++) + "]");
        }
    }
    // 2026-08-16：city.tilings.<tilingName>（半正/Laves 形状表，键动态）。
    if (cityJ.contains("tilings") && cityJ["tilings"].is_object()) {
        for (auto it = cityJ["tilings"].begin(); it != cityJ["tilings"].end(); ++it) {
            const std::string path = "city.tilings." + it.key();
            if (!it.value().is_object()) continue;
            warnUnknownKeys(it.value(), {"levels", "shapes", "baseGroups", "iconLevels"}, path);
            if (it.value().contains("shapes") && it.value()["shapes"].is_array()) {
                int si = 0;
                for (const auto& s : it.value()["shapes"])
                    warnUnknownKeys(s, kHexTriShapeKeys, path + ".shapes[" + std::to_string(si++) + "]");
            }
        }
    }
    // tech：阈值键 + techs 数组（含 levels）。
    const Json& tech = obj("tech");
    warnUnknownKeys(tech,
                    {"thresholdBase", "thresholdStep", "pointsPerCityLevel",
                     "preferencePerLevel", "playerCandidateCount", "techs"},
                    "tech");
    if (tech.contains("techs") && tech["techs"].is_array()) {
        idx = 0;
        for (const auto& tj : tech["techs"]) {
            warnUnknownKeys(tj, kTechKeys, "tech.techs[" + std::to_string(idx) + "]");
            if (tj.is_object() && tj.contains("levels") && tj["levels"].is_array()) {
                int lv = 0;
                for (const auto& groupJson : tj["levels"]) {
                    const std::string base = "tech.techs[" + std::to_string(idx)
                                             + "].levels[" + std::to_string(lv++) + "]";
                    if (!groupJson.is_array()) continue;
                    int bi = 0;
                    for (const auto& bj : groupJson)
                        warnUnknownKeys(bj, kLevelKeys, base + "[" + std::to_string(bi++) + "]");
                }
            }
            ++idx;
        }
    }
}

void warnMissingKeys(const Json& obj, std::initializer_list<const char*> required,
                     const std::string& path) {
    if (!obj.is_object()) {
        spdlog::warn("config: '{}' must be an object; required keys cannot be read", path);
        return;
    }
    for (const char* key : required) {
        if (!obj.contains(key))
            spdlog::warn("config: missing key '{}.{}' (built-in default used)", path, key);
    }
}

// These are the stable scalar portions of each JSONC file. Sparse arrays such
// as faction preferences intentionally remain optional and keep their defaults.
void warnMissingConfigKeys(const Json& root) {
    warnMissingKeys(root, {"map", "army", "sea", "terrain", "weapons", "buildings", "units",
                           "factions", "effect", "projectile", "economy", "city", "capital",
                           "sim", "render", "ui", "tech", "river", "allyGate", "texts"}, "<root>");
    const auto object = [&root](const char* key) -> const Json& {
        static const Json empty = Json::object();
        return root.contains(key) && root[key].is_object() ? root[key] : empty;
    };
    warnMissingKeys(object("map"), {"blockSize", "panelWidth", "capitalMinDistance",
                                     "cityTerrainWeight", "noiseGen", "mountainGen", "swampGen",
                                     "forceCoastRangeMultiplier",
                                     "forceCoastStrengthMultiplier", "tiling"}, "map");
    warnMissingKeys(object("army"), {"baseSpeed", "baseSize", "bounceJitterRangeRad",
                                      "spawnAngleStep"}, "army");
    warnMissingKeys(object("sea"), {"initialGoSeaProbability", "goSeaIncrease", "goSeaChanceConst",
                                     "goSeaChanceDenominator", "seaSpeedMult"}, "sea");
    warnMissingKeys(object("terrain"), {"mountain", "swamp"}, "terrain");
    warnMissingKeys(object("map").value("cityTerrainWeight", Json::object()),
                    {"land", "mountain", "swamp"}, "map.cityTerrainWeight");
    warnMissingKeys(object("map").value("noiseGen", Json::object()),
                    {"featureCount", "octaves", "lacunarity", "gain"}, "map.noiseGen");
    warnMissingKeys(object("map").value("mountainGen", Json::object()),
                    {"ridgeWeight", "ridgeSmoothPasses"}, "map.mountainGen");
    warnMissingKeys(object("map").value("swampGen", Json::object()),
                    {"riverWeight", "seaWeight", "lowWeight", "flatWeight", "mountainWeight",
                     "riverRangeU", "seaRangeU", "mountainRangeU", "slopeScale", "patchScale", "environmentWeight"},
                    "map.swampGen");
    warnMissingKeys(object("terrain").value("mountain", Json::object()),
                    {"enterChance", "speedMult", "projectileLifespanCostMult"},
                    "terrain.mountain");
    warnMissingKeys(object("terrain").value("swamp", Json::object()),
                    {"speedMultFast", "speedMultSlow", "speedThresholdMult"}, "terrain.swamp");
    warnMissingKeys(object("render").value("swamp", Json::object()),
                    {"amplitudeU", "periodU", "spacingU", "strokeWidthU", "colorDarken",
                     "minCellPx", "samplesPerPeriod", "maxLinesPerCell"}, "render.swamp");
    warnMissingKeys(object("render").value("sea", Json::object()),
                    {"amplitudeU", "periodU", "spacingU", "strokeWidthU", "color",
                     "phaseAmplitudeRad", "phaseFrequencyPerTick", "phaseOffsetRad",
                     "bobAmplitudeU", "bobFrequencyPerTick", "bobPhaseRad",
                     "lengthMinU", "lengthMaxU", "gapU", "rowJitterU", "endFadeU",
                     "opacityMin", "opacityMax", "phaseOffsetJitterRad",
                     "bobPhaseJitterRad", "minCellPx", "samplesPerPeriod"},
                    "render.sea");
    warnMissingKeys(object("projectile"), {"drawSize"}, "projectile");
    warnMissingKeys(object("economy"), {"initialEconomy", "perLandIncome", "cityBaseMult",
                                         "capitalBase"}, "economy");
    warnMissingKeys(object("capital"), {"relocationDelayTicks"}, "capital");
    warnMissingKeys(object("sim"), {"tickRate", "maxArmyGuard"}, "sim");
    warnMissingKeys(object("ui"), {"messageMaxShown"}, "ui");
    warnMissingKeys(object("city"), {"levelIncomeExponent", "levelRankExponent"}, "city");
    warnMissingKeys(object("effect"), {"bomb", "mine", "laser"}, "effect");
    warnMissingKeys(object("effect").value("bomb", Json::object()),
                    {"lifetimeTicks", "conquerEveryTicks", "expansionRate", "baseRadius"},
                    "effect.bomb");
    warnMissingKeys(object("effect").value("mine", Json::object()),
                    {"radius", "armTicks", "checkEveryTicks", "timeoutTicks", "triggerRadius",
                     "triggerBombRadius"},
                    "effect.mine");
    warnMissingKeys(object("effect").value("laser", Json::object()),
                    {"durationTicks", "length", "extendPerTick", "killExtraRadius",
                     "beamSpreadPIFrac"},
                    "effect.laser");
    warnMissingKeys(object("render"), {"windowWidth", "windowHeight", "armyDrawSize", "tile",
                                       "mountain", "swamp", "sea", "city", "capital", "player",
                                       "river"}, "render");
    warnMissingKeys(object("render").value("tile", Json::object()),
                    {"primary", "secondary", "white", "variation"}, "render.tile");
    warnMissingKeys(object("render").value("mountain", Json::object()),
                    {"sourceWidth", "sourceHeight", "strokeWidthPx", "areaReference", "segments",
                     "colorDarken"},
                    "render.mountain");
    warnMissingKeys(object("render").value("city", Json::object()),
                    {"lineMinCellPx", "lineThickness", "lineDarken", "iconDarken", "mix",
                     "spawnArrow"},
                    "render.city");
    warnMissingKeys(object("render").value("capital", Json::object()),
                    {"minIconSizePx", "lineThickness", "designatedAlpha"}, "render.capital");
    warnMissingKeys(object("render").value("player", Json::object()),
                    {"hoverCityRadius", "markerAlpha", "markerRotateSpeed", "markerRingMargin",
                     "markerArrowGap"},
                    "render.player");
    warnMissingKeys(object("render").value("river", Json::object()),
                    {"widthU", "color", "minPx", "minCellPx"}, "render.river");
    warnMissingKeys(object("river"), {"crossChance", "crossAngleJitterRad", "gen"}, "river");
    warnMissingKeys(object("allyGate"), {"leakPerCell", "tolerancePerCell", "alarmThreshold"},
                    "allyGate");
    warnMissingKeys(object("river").value("gen", Json::object()),
                    {"gradientWeight", "flowDownhill", "mouthWeight", "gmin", "gmax",
                     "gradientSmoothScale", "mountainSourceWeight", "maxStepsPerRiver", "sourceRetryPerRiver"},
                    "river.gen");
    warnMissingKeys(object("tech"), {"thresholdBase", "thresholdStep", "pointsPerCityLevel",
                                      "preferencePerLevel", "playerCandidateCount", "techs"}, "tech");
    if (root.contains("weapons") && root["weapons"].is_array()) {
        int i = 0;
        for (const auto& weapon : root["weapons"])
            warnMissingKeys(weapon, {"id"}, "weapons[" + std::to_string(i++) + "]");
    }
    if (root.contains("buildings") && root["buildings"].is_array()) {
        int i = 0;
        for (const auto& b : root["buildings"])
            warnMissingKeys(b, {"type"}, "buildings[" + std::to_string(i++) + "]");
    }
    if (root.contains("units") && root["units"].is_array()) {
        int i = 0;
        for (const auto& unit : root["units"])
            warnMissingKeys(unit, {"type"}, "units[" + std::to_string(i++) + "]");
    }
    if (root.contains("factions") && root["factions"].is_array()) {
        int i = 0;
        for (const auto& faction : root["factions"])
            warnMissingKeys(faction, {"id", "name", "description", "nameColors", "color",
                                      "secondary"},
                            "factions[" + std::to_string(i++) + "]");
    }
}

}  // namespace

// 默认构造：内置全部密铺等级/形状表（P1.2 起 square/hex/tri/半正/Laves 统一），
// 保证裸 City{} 即可用（Map::cityConfig_、单测直接构造等；Config 自身成员亦由本构造填充）。
Config::City::City() { initDefaultCity(*this); }

// 默认构造：内置武器 profile 表（id 与 ArmyType 同名同序）就位，裸 Config{} 即可用。
Config::Config() { initWeapons(weapons); }

Config loadConfigText(const std::string& jsonText, bool* loaded) {
    if (loaded) *loaded = false;
    Config cfg;
    initDefaultFactionsImpl(cfg.factions);

    Json root;
    std::string parseError;
    if (!parseJsonc(jsonText, root, &parseError)) {
        spdlog::warn("config JSONC parse failed ({}), using defaults", parseError);
        return cfg;
    }

    try {
    // ---- map ----
    // P1.1（2026-08）：map.file/width/height 已从 config 移除——地图在菜单界面手动选择，
    // 运行时由 Options/Application/Headless 注入；config 不再读取这三个键（缺键回退默认）。
    if (root.contains("map") && root["map"].is_object()) {
        const auto& mapJson = root["map"];
        cfg.map.blockSize = getInt(mapJson, "blockSize", cfg.map.blockSize);
        cfg.map.panelWidth = getInt(mapJson, "panelWidth", cfg.map.panelWidth);
        cfg.map.capitalMinDistance =
            getInt(mapJson, "capitalMinDistance", cfg.map.capitalMinDistance);
        if (mapJson.contains("cityTerrainWeight") && mapJson["cityTerrainWeight"].is_object()) {
            const auto& cw = mapJson["cityTerrainWeight"];
            cfg.map.cityTerrainWeight.land =
                getNum(cw, "land", cfg.map.cityTerrainWeight.land);
            cfg.map.cityTerrainWeight.mountain =
                getNum(cw, "mountain", cfg.map.cityTerrainWeight.mountain);
            cfg.map.cityTerrainWeight.swamp =
                getNum(cw, "swamp", cfg.map.cityTerrainWeight.swamp);
        }
        if (mapJson.contains("noiseGen") && mapJson["noiseGen"].is_object()) {
            const auto& ng = mapJson["noiseGen"];
            cfg.map.noiseGen.featureCount = getNum(ng, "featureCount", cfg.map.noiseGen.featureCount);
            cfg.map.noiseGen.octaves = getInt(ng, "octaves", cfg.map.noiseGen.octaves);
            cfg.map.noiseGen.lacunarity = getNum(ng, "lacunarity", cfg.map.noiseGen.lacunarity);
            cfg.map.noiseGen.gain = getNum(ng, "gain", cfg.map.noiseGen.gain);
        }
        if (mapJson.contains("mountainGen") && mapJson["mountainGen"].is_object()) {
            const auto& mg = mapJson["mountainGen"];
            cfg.map.mountainGen.ridgeWeight = getNum(mg, "ridgeWeight", cfg.map.mountainGen.ridgeWeight);
            cfg.map.mountainGen.ridgeSmoothPasses =
                getInt(mg, "ridgeSmoothPasses", cfg.map.mountainGen.ridgeSmoothPasses);
        }
        if (mapJson.contains("swampGen") && mapJson["swampGen"].is_object()) {
            const auto& sg = mapJson["swampGen"];
            cfg.map.swampGen.riverWeight =
                getNum(sg, "riverWeight", cfg.map.swampGen.riverWeight);
            cfg.map.swampGen.seaWeight = getNum(sg, "seaWeight", cfg.map.swampGen.seaWeight);
            cfg.map.swampGen.lowWeight = getNum(sg, "lowWeight", cfg.map.swampGen.lowWeight);
            cfg.map.swampGen.flatWeight = getNum(sg, "flatWeight", cfg.map.swampGen.flatWeight);
            cfg.map.swampGen.mountainWeight =
                getNum(sg, "mountainWeight", cfg.map.swampGen.mountainWeight);
            cfg.map.swampGen.riverRangeU =
                getNum(sg, "riverRangeU", cfg.map.swampGen.riverRangeU);
            cfg.map.swampGen.seaRangeU = getNum(sg, "seaRangeU", cfg.map.swampGen.seaRangeU);
            cfg.map.swampGen.mountainRangeU =
                getNum(sg, "mountainRangeU", cfg.map.swampGen.mountainRangeU);
            cfg.map.swampGen.slopeScale = getNum(sg, "slopeScale", cfg.map.swampGen.slopeScale);
            cfg.map.swampGen.patchScale = getNum(sg, "patchScale", cfg.map.swampGen.patchScale);
            cfg.map.swampGen.environmentWeight =
                getNum(sg, "environmentWeight", cfg.map.swampGen.environmentWeight);
        }
        cfg.map.forceCoastRangeMultiplier =
            getNum(mapJson, "forceCoastRangeMultiplier", cfg.map.forceCoastRangeMultiplier);
        cfg.map.forceCoastStrengthMultiplier =
            getNum(mapJson, "forceCoastStrengthMultiplier", cfg.map.forceCoastStrengthMultiplier);
        // P12：密铺类型（square/hex/tri）。预装 .landmap 恒为方形；非方形由随机图生成器产出。
        cfg.map.tiling = getStr(mapJson, "tiling", cfg.map.tiling);
    }

    // ---- army ----
    if (root.contains("army") && root["army"].is_object()) {
        const auto& armyJson = root["army"];
        cfg.army.baseSpeed = getNum(armyJson, "baseSpeed", cfg.army.baseSpeed);
        cfg.army.baseSize = getNum(armyJson, "baseSize", cfg.army.baseSize);
        cfg.army.bounceJitterRangeRad = getNum(armyJson, "bounceJitterRangeRad",
                                               cfg.army.bounceJitterRangeRad);
        cfg.army.spawnAngleStep = getNum(armyJson, "spawnAngleStep", cfg.army.spawnAngleStep);
    }

    // ---- sea ----
    if (root.contains("sea") && root["sea"].is_object()) {
        const auto& seaJson = root["sea"];
        cfg.sea.initialGoSeaProbability = getNum(seaJson, "initialGoSeaProbability",
                                                 cfg.sea.initialGoSeaProbability);
        cfg.sea.goSeaIncrease = getNum(seaJson, "goSeaIncrease", cfg.sea.goSeaIncrease);
        cfg.sea.goSeaChanceConst = getNum(seaJson, "goSeaChanceConst", cfg.sea.goSeaChanceConst);
        cfg.sea.goSeaChanceDenominator =
            getNum(seaJson, "goSeaChanceDenominator", cfg.sea.goSeaChanceDenominator);
        cfg.sea.seaSpeedMult = getNum(seaJson, "seaSpeedMult", cfg.sea.seaSpeedMult);
    }

    // ---- terrain（地形系统 §3/§4/§9）----
    if (root.contains("terrain") && root["terrain"].is_object()) {
        const auto& tJson = root["terrain"];
        if (tJson.contains("mountain") && tJson["mountain"].is_object()) {
            const auto& mtn = tJson["mountain"];
            cfg.terrain.mountain.enterChance =
                getNum(mtn, "enterChance", cfg.terrain.mountain.enterChance);
            cfg.terrain.mountain.speedMult =
                getNum(mtn, "speedMult", cfg.terrain.mountain.speedMult);
            cfg.terrain.mountain.projectileLifespanCostMult = getNum(
                mtn, "projectileLifespanCostMult",
                cfg.terrain.mountain.projectileLifespanCostMult);
        }
        if (tJson.contains("swamp") && tJson["swamp"].is_object()) {
            const auto& swamp = tJson["swamp"];
            cfg.terrain.swamp.speedMultFast =
                getNum(swamp, "speedMultFast", cfg.terrain.swamp.speedMultFast);
            cfg.terrain.swamp.speedMultSlow =
                getNum(swamp, "speedMultSlow", cfg.terrain.swamp.speedMultSlow);
            cfg.terrain.swamp.speedThresholdMult = getNum(
                swamp, "speedThresholdMult", cfg.terrain.swamp.speedThresholdMult);
        }
    }

    // ---- river（河流系统 §6.4）----
    if (root.contains("river") && root["river"].is_object()) {
        const auto& riverJson = root["river"];
        cfg.river.crossChance = getNum(riverJson, "crossChance", cfg.river.crossChance);
        cfg.river.crossAngleJitterRad =
            getNum(riverJson, "crossAngleJitterRad", cfg.river.crossAngleJitterRad);
        const auto& genJson =
            riverJson.contains("gen") ? riverJson["gen"] : Json::object();
        if (genJson.is_object()) {
            cfg.river.gen.gradientWeight =
                getNum(genJson, "gradientWeight", cfg.river.gen.gradientWeight);
            cfg.river.gen.flowDownhill =
                getBool(genJson, "flowDownhill", cfg.river.gen.flowDownhill);
            cfg.river.gen.mouthWeight = getNum(genJson, "mouthWeight", cfg.river.gen.mouthWeight);
            cfg.river.gen.gmin = getNum(genJson, "gmin", cfg.river.gen.gmin);
            cfg.river.gen.gmax = getNum(genJson, "gmax", cfg.river.gen.gmax);
            cfg.river.gen.gradientSmoothScale =
                getNum(genJson, "gradientSmoothScale", cfg.river.gen.gradientSmoothScale);
            cfg.river.gen.mountainSourceWeight =
                getNum(genJson, "mountainSourceWeight", cfg.river.gen.mountainSourceWeight);
            cfg.river.gen.maxStepsPerRiver =
                getInt(genJson, "maxStepsPerRiver", cfg.river.gen.maxStepsPerRiver);
            cfg.river.gen.sourceRetryPerRiver =
                getInt(genJson, "sourceRetryPerRiver", cfg.river.gen.sourceRetryPerRiver);
        }
    }

    // ---- allyGate（盟友边界闸门；开发文档 §12）----
    if (root.contains("allyGate") && root["allyGate"].is_object()) {
        const auto& gateJson = root["allyGate"];
        cfg.allyGate.leakPerCell =
            getNum(gateJson, "leakPerCell", cfg.allyGate.leakPerCell);
        cfg.allyGate.tolerancePerCell =
            getNum(gateJson, "tolerancePerCell", cfg.allyGate.tolerancePerCell);
        cfg.allyGate.alarmThreshold =
            getNum(gateJson, "alarmThreshold", cfg.allyGate.alarmThreshold);
    }

    // ---- buildings（建筑定义 + 建筑专属标量；建筑系统规格 §5）----
    // 记录表（连接键 type）：**先于 units/weapons 的消费方**解析（建筑的 weapon 引用在后面校验）。
    if (root.contains("buildings") && root["buildings"].is_array()) {
        for (const auto& bj : root["buildings"]) {
            if (!bj.is_object()) continue;
            BuildingType type{};
            if (!buildingTypeFromName(getStr(bj, "type", ""), type)) {
                spdlog::warn("config buildings: unknown type '{}' ignored", getStr(bj, "type", ""));
                continue;
            }
            auto& def = cfg.buildings[static_cast<size_t>(static_cast<int>(type))];
            def.type = type;
            def.cost = getNum(bj, "cost", def.cost);
            def.scale = getNum(bj, "scale", def.scale);
            def.yOffset = getNum(bj, "yOffset", def.yOffset);
            // aiEnabled：CSV 是字符串 "true"/"false"，jsonc/内置也是同一形态；容错数字 0/1。
            if (bj.contains("aiEnabled")) {
                const Json& v = bj["aiEnabled"];
                if (v.is_boolean()) def.aiEnabled = v.get<bool>() ? 1 : 0;
                else if (v.is_number()) def.aiEnabled = v.get<double>() != 0.0 ? 1 : 0;
                else if (v.is_string()) {
                    const std::string t = v.get<std::string>();
                    def.aiEnabled = (t == "true" || t == "1") ? 1 : 0;
                }
            }
            def.aiPreference = getNum(bj, "aiPreference", def.aiPreference);
            def.needsFacing = getBool(bj, "needsFacing", def.needsFacing);
            def.requiresCoastal = getBool(bj, "requiresCoastal", def.requiresCoastal);
            def.turnToFacing = getBool(bj, "turnToFacing", def.turnToFacing);
            def.weapon = getStr(bj, "weapon", def.weapon);
            if (bj.contains("onDestroy") && bj["onDestroy"].is_array()) {
                def.onDestroy.clear();
                for (const auto& e : bj["onDestroy"]) {
                    if (!e.is_string()) continue;
                    const DeathEffect de = deathEffectFromName(e.get<std::string>());
                    if (de == DeathEffect::none) {
                        spdlog::warn("config buildings: '{}' onDestroy entry '{}' is unknown/ignored",
                                     buildingTypeName(type), e.get<std::string>());
                        continue;
                    }
                    def.onDestroy.push_back(de);
                }
            }
            const std::string placementName = getStr(bj, "placement", "");
            if (!placementName.empty()) {
                PlacementStrategy strategy{};
                if (!placementStrategyFromName(placementName, strategy)) {
                    // 未知策略 id：**记入错误集合**（规格 §5.2：不静默回退），validate 直接失败。
                    cfg.buildingsCfg.unknownPlacements.push_back(
                        buildingTypeName(type) + ":" + placementName);
                } else {
                    def.placement = strategy;
                }
            }
        }
    }
    // 建筑专属标量（buildings 段的同级键；与定义数组同名会让出的键放这里）。
    if (root.contains("buildingsCfg") && root["buildingsCfg"].is_object()) {
        const auto& bc = root["buildingsCfg"];
        cfg.buildingsCfg.queueLimit =
            getInt(bc, "queueLimit", cfg.buildingsCfg.queueLimit);
        cfg.buildingsCfg.placementSampleCount =
            getInt(bc, "placementSampleCount", cfg.buildingsCfg.placementSampleCount);
        cfg.buildingsCfg.facingSampleCount =
            getInt(bc, "facingSampleCount", cfg.buildingsCfg.facingSampleCount);
        cfg.buildingsCfg.directionSimDistance =
            getInt(bc, "directionSimDistance", cfg.buildingsCfg.directionSimDistance);
    }

    // ---- weapons（武器 profile 表；buildings 规格 §5.4）----
    // 记录表（连接键 id）：枪械/炮塔共用。**先于 units 解析**——兵种的 weapon 引用只校验
    // "id 是否存在"，故 weapons 必须先就位（顺序依赖，勿调换）。
    if (root.contains("weapons") && root["weapons"].is_array()) {
        for (const auto& wj : root["weapons"]) {
            if (!wj.is_object()) continue;
            const std::string id = getStr(wj, "id", "");
            if (id.empty()) {
                spdlog::warn("config weapons: entry without 'id' ignored");
                continue;
            }
            int wi = cfg.weaponIndex(id);
            if (wi < 0) {
                cfg.weapons.push_back(Config::Weapon{});
                wi = static_cast<int>(cfg.weapons.size()) - 1;
                cfg.weapons[static_cast<size_t>(wi)].id = id;
            }
            auto& w = cfg.weapons[static_cast<size_t>(wi)];
            w.periodic = periodicFromName(getStr(wj, "periodic", periodicName(w.periodic)));
            w.periodTicks = getInt(wj, "periodTicks", w.periodTicks);
            w.bulletSpeed = getNum(wj, "bulletSpeed", w.bulletSpeed);
            w.bulletSpeedJitter = getNum(wj, "bulletSpeedJitter", w.bulletSpeedJitter);
            w.bulletCount = getInt(wj, "bulletCount", w.bulletCount);
            w.bulletLifespanTicks = getInt(wj, "bulletLifespanTicks", w.bulletLifespanTicks);
            w.bulletSize = getNum(wj, "bulletSize", w.bulletSize);
            w.bulletSpreadPIFrac = getNum(wj, "bulletSpreadPIFrac", w.bulletSpreadPIFrac);
            w.bulletSpreadJitterFrac =
                getNum(wj, "bulletSpreadJitterFrac", w.bulletSpreadJitterFrac);
        }
    }

    // ---- units ----
    if (root.contains("units") && root["units"].is_array()) {
        for (const auto& unitJson : root["units"]) {
            if (!unitJson.is_object()) continue;
            const int idx = unitIndex(getStr(unitJson, "type", ""));
            if (idx < 0 || idx >= static_cast<int>(cfg.units.size())) continue;
            cfg.units[idx].cost = getNum(unitJson, "cost", cfg.units[idx].cost);
            cfg.units[idx].speedMult = getNum(unitJson, "speedMult", cfg.units[idx].speedMult);
            cfg.units[idx].sizeMult = getNum(unitJson, "sizeMult", cfg.units[idx].sizeMult);
            cfg.units[idx].bounceMult = getNum(unitJson, "bounceMult", cfg.units[idx].bounceMult);
            cfg.units[idx].visualRadius =
                getNum(unitJson, "visualRadius", cfg.units[idx].visualRadius);
            cfg.units[idx].mountainEnterMult =
                getNum(unitJson, "mountainEnterMult", cfg.units[idx].mountainEnterMult);
            cfg.units[idx].riverCrossMult =
                getNum(unitJson, "riverCrossMult", cfg.units[idx].riverCrossMult);
            cfg.units[idx].mountainNoSlow =
                getBool(unitJson, "mountainNoSlow", cfg.units[idx].mountainNoSlow);
            // 行为：死亡特效（缺键保持默认）。周期动作/射弹属性来自 cfg.weapon(weapon)。
            cfg.units[idx].deathEffect =
                deathEffectFromName(getStr(unitJson, "deathEffect",
                                           deathEffectName(cfg.units[idx].deathEffect)));
            cfg.units[idx].weapon = getStr(unitJson, "weapon", cfg.units[idx].weapon);
        }
    }

    // ---- factions ----
    if (root.contains("factions") && root["factions"].is_array()) {
        for (const auto& factionJson : root["factions"]) {
            if (!factionJson.is_object()) continue;
            const int id = getInt(factionJson, "id", -1);
            if (id < 0 || id >= kMaxFactionCount) continue;
            if (id >= static_cast<int>(cfg.factions.size())) {
                const size_t oldSize = cfg.factions.size();
                cfg.factions.resize(static_cast<size_t>(id + 1));
                for (size_t i = oldSize; i < cfg.factions.size(); ++i) {
                    cfg.factions[i].id = static_cast<int>(i);
                    cfg.factions[i].name = "势力" + std::to_string(i);
                    cfg.factions[i].nameColors = {"primary"};
                }
            }
            auto& fdef = cfg.factions[static_cast<std::size_t>(id)];
            fdef.id = id;
            fdef.name = getStr(factionJson, "name", fdef.name.empty()
                                                        ? "势力" + std::to_string(id)
                                                        : fdef.name);
            fdef.description = getStr(factionJson, "description", fdef.description);
            if (factionJson.contains("nameColors") && factionJson["nameColors"].is_array()) {
                fdef.nameColors.clear();
                for (const auto& color : factionJson["nameColors"])
                    if (color.is_string()) fdef.nameColors.push_back(color.get<std::string>());
            }
            if (factionJson.contains("color") && factionJson["color"].is_array()
                && factionJson["color"].size() == 3
                && std::all_of(factionJson["color"].begin(), factionJson["color"].end(),
                               [](const Json& v) { return v.is_number(); })) {
                fdef.color[0] = factionJson["color"][0].get<int>();
                fdef.color[1] = factionJson["color"][1].get<int>();
                fdef.color[2] = factionJson["color"][2].get<int>();
            } else if (factionJson.contains("color")) {
                spdlog::warn("faction {} color must be an array of 3 numbers; using default", id);
            }
            // 双色系统（⑫）：副色（浅灰默认；缺键保持默认）。
            if (factionJson.contains("secondary") && factionJson["secondary"].is_array()
                && factionJson["secondary"].size() == 3
                && std::all_of(factionJson["secondary"].begin(), factionJson["secondary"].end(),
                               [](const Json& v) { return v.is_number(); })) {
                fdef.secondary[0] = factionJson["secondary"][0].get<int>();
                fdef.secondary[1] = factionJson["secondary"][1].get<int>();
                fdef.secondary[2] = factionJson["secondary"][2].get<int>();
            } else if (factionJson.contains("secondary")) {
                spdlog::warn("faction {} secondary must be an array of 3 numbers; using default", id);
            }
            // P11 改版：兵种偏好系数（原 costDiv 价格折扣已移除）。
            if (factionJson.contains("unitPreference") && factionJson["unitPreference"].is_object()) {
                for (const auto& [name, value] : factionJson["unitPreference"].items()) {
                    const int ui = unitIndex(name);
                    if (ui >= 0 && value.is_number()) {
                        fdef.unitPreference[ui] = value.get<double>();
                    }
                }
            }
            parseBuffDefs(factionJson, "buffs", fdef.buffs);
            syncFactionLegacyFields(fdef);
        }
    }

    // ---- effect ----
    if (root.contains("effect") && root["effect"].is_object()) {
        const auto& effectJson = root["effect"];
        if (effectJson.contains("bomb") && effectJson["bomb"].is_object()) {
            cfg.effect.bomb.lifetimeTicks =
                getInt(effectJson["bomb"], "lifetimeTicks", cfg.effect.bomb.lifetimeTicks);
            cfg.effect.bomb.conquerEveryTicks = getInt(effectJson["bomb"], "conquerEveryTicks",
                                                       cfg.effect.bomb.conquerEveryTicks);
            cfg.effect.bomb.expansionRate =
                getNum(effectJson["bomb"], "expansionRate", cfg.effect.bomb.expansionRate);
            cfg.effect.bomb.baseRadius =
                getNum(effectJson["bomb"], "baseRadius", cfg.effect.bomb.baseRadius);
        }
        if (effectJson.contains("mine") && effectJson["mine"].is_object()) {
            const auto& mineJson = effectJson["mine"];
            cfg.effect.mine.radius = getNum(mineJson, "radius", cfg.effect.mine.radius);
            cfg.effect.mine.armTicks = getInt(mineJson, "armTicks", cfg.effect.mine.armTicks);
            cfg.effect.mine.checkEveryTicks =
                getInt(mineJson, "checkEveryTicks", cfg.effect.mine.checkEveryTicks);
            cfg.effect.mine.timeoutTicks =
                getInt(mineJson, "timeoutTicks", cfg.effect.mine.timeoutTicks);
            cfg.effect.mine.triggerRadius =
                getNum(mineJson, "triggerRadius", cfg.effect.mine.triggerRadius);
            cfg.effect.mine.triggerBombRadius =
                getNum(mineJson, "triggerBombRadius", cfg.effect.mine.triggerBombRadius);
        }
        if (effectJson.contains("laser") && effectJson["laser"].is_object()) {
            const auto& laserJson = effectJson["laser"];
            cfg.effect.laser.durationTicks =
                getInt(laserJson, "durationTicks", cfg.effect.laser.durationTicks);
            cfg.effect.laser.length = getNum(laserJson, "length", cfg.effect.laser.length);
            cfg.effect.laser.extendPerTick =
                getInt(laserJson, "extendPerTick", cfg.effect.laser.extendPerTick);
            cfg.effect.laser.killExtraRadius =
                getNum(laserJson, "killExtraRadius", cfg.effect.laser.killExtraRadius);
            cfg.effect.laser.beamSpreadPIFrac =
                getNum(laserJson, "beamSpreadPIFrac", cfg.effect.laser.beamSpreadPIFrac);
        }
    }

    // ---- projectile（P9 射弹全局参数）----
    if (root.contains("projectile") && root["projectile"].is_object()) {
        const auto& pj = root["projectile"];
        cfg.projectile.drawSize = getInt(pj, "drawSize", cfg.projectile.drawSize);
    }

    // ---- economy（P14 经济重构：朴素逐 tick 收入；删旧魔法公式键）----
    if (root.contains("economy") && root["economy"].is_object()) {
        const auto& economyJson = root["economy"];
        cfg.economy.initialEconomy =
            getNum(economyJson, "initialEconomy", cfg.economy.initialEconomy);
        cfg.economy.perLandIncome =
            getNum(economyJson, "perLandIncome", cfg.economy.perLandIncome);
        cfg.economy.cityBaseMult =
            getNum(economyJson, "cityBaseMult", cfg.economy.cityBaseMult);
        cfg.economy.capitalBase = getNum(economyJson, "capitalBase", cfg.economy.capitalBase);
    }

    // ---- city（P13 城市系统：等级幂律指数 + 按密铺形状表）----
    if (root.contains("city") && root["city"].is_object()) {
        const auto& cityJson = root["city"];
        cfg.city.levelIncomeExponent =
            getNum(cityJson, "levelIncomeExponent", cfg.city.levelIncomeExponent);
        cfg.city.levelRankExponent =
            getNum(cityJson, "levelRankExponent", cfg.city.levelRankExponent);
        // 正方形 shapes 覆盖（可选）：P1.2 起仅支持泛化 [{level, cells:[dx,dy], ...}]，
        // 不再兼容旧 [{level, w, h}]。缺省保持内置表/data/city_shapes.jsonc。
        // 命中 sets[0]（square）；JSON 侧沿用 `shapes` 具名键以兼容旧文件。
        if (cityJson.contains("shapes") && cityJson["shapes"].is_array()) {
            Json squareObj;
            squareObj["levels"] = cfg.city.sets[0].levels;
            squareObj["shapes"] = cityJson["shapes"];
            parseTilingSetJson(squareObj, cfg.city.sets[0]);
        }
        // P12：六/三角形状表（可选）。P1.2 起 cells 统一为 [dx, dy] 世界单位 U 偏移；
        // 解析逻辑 = parseTilingSetJson（匿名命名空间，与 data/city_shapes.jsonc 共用）。
        if (cityJson.contains("hex") && cityJson["hex"].is_object())
            parseTilingSetJson(cityJson["hex"], cfg.city.sets[1]);
        if (cityJson.contains("tri") && cityJson["tri"].is_object())
            parseTilingSetJson(cityJson["tri"], cfg.city.sets[2]);
        // 任意密铺形状表（按 tilingName 存；含 square/hex/tri，同名键以后者为准）。
        if (cityJson.contains("tilings") && cityJson["tilings"].is_object()) {
            for (auto it = cityJson["tilings"].begin(); it != cityJson["tilings"].end(); ++it) {
                const TilingType tt = tilingFromName(it.key());
                const int idx = static_cast<int>(tt);
                if (idx < 0 || idx >= kTilingTypeCount) continue;
                if (!it.value().is_object()) continue;
                parseTilingSetJson(it.value(), cfg.city.sets[static_cast<size_t>(idx)]);
            }
        }
    }

    // ---- capital（P15 迁都状态机）----
    if (root.contains("capital") && root["capital"].is_object()) {
        const auto& capJ = root["capital"];
        cfg.capital.relocationDelayTicks =
            getNum(capJ, "relocationDelayTicks", cfg.capital.relocationDelayTicks);
    }

    // ---- sim ----
    if (root.contains("sim") && root["sim"].is_object()) {
        const auto& simJson = root["sim"];
        cfg.sim.tickRate = getNum(simJson, "tickRate", cfg.sim.tickRate);
        cfg.sim.maxArmyGuard = getInt(simJson, "maxArmyGuard", cfg.sim.maxArmyGuard);
    }

    // ---- render ----
    if (root.contains("render") && root["render"].is_object()) {
        const auto& renderJson = root["render"];
        cfg.render.windowWidth = getInt(renderJson, "windowWidth", cfg.render.windowWidth);
        cfg.render.windowHeight = getInt(renderJson, "windowHeight", cfg.render.windowHeight);
        cfg.render.armyDrawSize = getInt(renderJson, "armyDrawSize", cfg.render.armyDrawSize);
        if (renderJson.contains("mountain") && renderJson["mountain"].is_object()) {
            const auto& rm = renderJson["mountain"];
            cfg.render.mountain.sourceWidth =
                getInt(rm, "sourceWidth", cfg.render.mountain.sourceWidth);
            cfg.render.mountain.sourceHeight =
                getInt(rm, "sourceHeight", cfg.render.mountain.sourceHeight);
            cfg.render.mountain.strokeWidthPx =
                getNum(rm, "strokeWidthPx", cfg.render.mountain.strokeWidthPx);
            cfg.render.mountain.areaReference =
                getNum(rm, "areaReference", cfg.render.mountain.areaReference);
            cfg.render.mountain.colorDarken =
                getNum(rm, "colorDarken", cfg.render.mountain.colorDarken);
            if (rm.contains("segments") && rm["segments"].is_array()) {
                std::vector<std::array<double, 4>> segments;
                for (const auto& segment : rm["segments"])
                    if (segment.is_array() && segment.size() == 4 &&
                        std::all_of(segment.begin(), segment.end(),
                                    [](const Json& value) { return value.is_number(); }))
                        segments.push_back({segment[0].get<double>(), segment[1].get<double>(),
                                            segment[2].get<double>(), segment[3].get<double>()});
                if (!segments.empty()) cfg.render.mountain.segments = std::move(segments);
            }
        }
        if (renderJson.contains("swamp") && renderJson["swamp"].is_object()) {
            const auto& rs = renderJson["swamp"];
            cfg.render.swamp.amplitudeU =
                getNum(rs, "amplitudeU", cfg.render.swamp.amplitudeU);
            cfg.render.swamp.periodU = getNum(rs, "periodU", cfg.render.swamp.periodU);
            cfg.render.swamp.spacingU = getNum(rs, "spacingU", cfg.render.swamp.spacingU);
            cfg.render.swamp.strokeWidthU =
                getNum(rs, "strokeWidthU", cfg.render.swamp.strokeWidthU);
            cfg.render.swamp.colorDarken =
                getNum(rs, "colorDarken", cfg.render.swamp.colorDarken);
            cfg.render.swamp.minCellPx = getNum(rs, "minCellPx", cfg.render.swamp.minCellPx);
            cfg.render.swamp.samplesPerPeriod =
                getInt(rs, "samplesPerPeriod", cfg.render.swamp.samplesPerPeriod);
            cfg.render.swamp.maxLinesPerCell =
                getInt(rs, "maxLinesPerCell", cfg.render.swamp.maxLinesPerCell);
        }
        if (renderJson.contains("sea") && renderJson["sea"].is_object()) {
            const auto& rs = renderJson["sea"];
            cfg.render.sea.amplitudeU = getNum(rs, "amplitudeU", cfg.render.sea.amplitudeU);
            cfg.render.sea.periodU = getNum(rs, "periodU", cfg.render.sea.periodU);
            cfg.render.sea.spacingU = getNum(rs, "spacingU", cfg.render.sea.spacingU);
            cfg.render.sea.strokeWidthU =
                getNum(rs, "strokeWidthU", cfg.render.sea.strokeWidthU);
            if (rs.contains("color") && rs["color"].is_array() && rs["color"].size() == 3 &&
                std::all_of(rs["color"].begin(), rs["color"].end(),
                            [](const Json& value) { return value.is_number_integer(); })) {
                cfg.render.sea.color = {rs["color"][0].get<int>(), rs["color"][1].get<int>(),
                                        rs["color"][2].get<int>()};
            }
            cfg.render.sea.phaseAmplitudeRad = getNum(
                rs, "phaseAmplitudeRad", cfg.render.sea.phaseAmplitudeRad);
            cfg.render.sea.phaseFrequencyPerTick = getNum(
                rs, "phaseFrequencyPerTick", cfg.render.sea.phaseFrequencyPerTick);
            cfg.render.sea.phaseOffsetRad =
                getNum(rs, "phaseOffsetRad", cfg.render.sea.phaseOffsetRad);
            cfg.render.sea.bobAmplitudeU =
                getNum(rs, "bobAmplitudeU", cfg.render.sea.bobAmplitudeU);
            cfg.render.sea.bobFrequencyPerTick = getNum(
                rs, "bobFrequencyPerTick", cfg.render.sea.bobFrequencyPerTick);
            cfg.render.sea.bobPhaseRad = getNum(rs, "bobPhaseRad", cfg.render.sea.bobPhaseRad);
            cfg.render.sea.lengthMinU = getNum(rs, "lengthMinU", cfg.render.sea.lengthMinU);
            cfg.render.sea.lengthMaxU = getNum(rs, "lengthMaxU", cfg.render.sea.lengthMaxU);
            cfg.render.sea.gapU = getNum(rs, "gapU", cfg.render.sea.gapU);
            cfg.render.sea.rowJitterU = getNum(rs, "rowJitterU", cfg.render.sea.rowJitterU);
            cfg.render.sea.endFadeU = getNum(rs, "endFadeU", cfg.render.sea.endFadeU);
            cfg.render.sea.opacityMin = getNum(rs, "opacityMin", cfg.render.sea.opacityMin);
            cfg.render.sea.opacityMax = getNum(rs, "opacityMax", cfg.render.sea.opacityMax);
            cfg.render.sea.phaseOffsetJitterRad = getNum(
                rs, "phaseOffsetJitterRad", cfg.render.sea.phaseOffsetJitterRad);
            cfg.render.sea.bobPhaseJitterRad = getNum(
                rs, "bobPhaseJitterRad", cfg.render.sea.bobPhaseJitterRad);
            cfg.render.sea.minCellPx = getNum(rs, "minCellPx", cfg.render.sea.minCellPx);
            cfg.render.sea.samplesPerPeriod =
                getInt(rs, "samplesPerPeriod", cfg.render.sea.samplesPerPeriod);
        }
        // P13 城市渲染常数（lineMinCellPx/lineThickness/lineDarken/iconDarken/mix；P1.2 删 iconScale）。
        if (renderJson.contains("city") && renderJson["city"].is_object()) {
            const auto& rc = renderJson["city"];
            cfg.render.city.lineMinCellPx =
                getNum(rc, "lineMinCellPx", cfg.render.city.lineMinCellPx);
            cfg.render.city.lineThickness =
                getNum(rc, "lineThickness", cfg.render.city.lineThickness);
            cfg.render.city.lineDarken = getNum(rc, "lineDarken", cfg.render.city.lineDarken);
            cfg.render.city.iconDarken = getNum(rc, "iconDarken", cfg.render.city.iconDarken);
            // 双色系统（⑫）：城市图标 主:副:黑 混合比例（render.city.mix）。
            if (rc.contains("mix") && rc["mix"].is_object()) {
                const auto& mix = rc["mix"];
                cfg.render.city.mix.primary = getNum(mix, "primary", cfg.render.city.mix.primary);
                cfg.render.city.mix.secondary =
                    getNum(mix, "secondary", cfg.render.city.mix.secondary);
                cfg.render.city.mix.black = getNum(mix, "black", cfg.render.city.mix.black);
            }
            if (rc.contains("spawnArrow") && rc["spawnArrow"].is_object()) {
                const auto& arrow = rc["spawnArrow"];
                cfg.render.city.spawnArrow.primary =
                    getNum(arrow, "primary", cfg.render.city.spawnArrow.primary);
                cfg.render.city.spawnArrow.secondary =
                    getNum(arrow, "secondary", cfg.render.city.spawnArrow.secondary);
                cfg.render.city.spawnArrow.black =
                    getNum(arrow, "black", cfg.render.city.spawnArrow.black);
                cfg.render.city.spawnArrow.areaDivisor =
                    getNum(arrow, "areaDivisor", cfg.render.city.spawnArrow.areaDivisor);
            }
            // iconFitScale / iconFitOffsetY：已外置到 data/city_icon_fits.jsonc（2026-08-26），
            // 由 loadCityIconFits 加载，不再读 config.jsonc。
        }
        // 双色系统（⑫）：地块格 主:副:白 混合比例（render.tile）。
        if (renderJson.contains("tile") && renderJson["tile"].is_object()) {
            const auto& tile = renderJson["tile"];
            cfg.render.tileMix.primary = getNum(tile, "primary", cfg.render.tileMix.primary);
            cfg.render.tileMix.secondary = getNum(tile, "secondary", cfg.render.tileMix.secondary);
            cfg.render.tileMix.white = getNum(tile, "white", cfg.render.tileMix.white);
            cfg.render.tileMix.variation = getNum(tile, "variation", cfg.render.tileMix.variation);
        }
        // P15 首都渲染常数（render.capital）。
        if (renderJson.contains("capital") && renderJson["capital"].is_object()) {
            const auto& rcap = renderJson["capital"];
            cfg.render.capital.minIconSizePx =
                getInt(rcap, "minIconSizePx", cfg.render.capital.minIconSizePx);
            cfg.render.capital.lineThickness =
                getNum(rcap, "lineThickness", cfg.render.capital.lineThickness);
            cfg.render.capital.designatedAlpha =
                getNum(rcap, "designatedAlpha", cfg.render.capital.designatedAlpha);
        }
        // 城市选择命中与产兵指示参数（hoverCityRadius 虽参与交互判定，配置随 render.player 管理）。
        if (renderJson.contains("player") && renderJson["player"].is_object()) {
            const auto& playerJson = renderJson["player"];
            cfg.render.player.hoverCityRadius =
                getNum(playerJson, "hoverCityRadius", cfg.render.player.hoverCityRadius);
            cfg.render.player.markerAlpha =
                getNum(playerJson, "markerAlpha", cfg.render.player.markerAlpha);
            cfg.render.player.markerRotateSpeed =
                getNum(playerJson, "markerRotateSpeed", cfg.render.player.markerRotateSpeed);
            cfg.render.player.markerRingMargin =
                getNum(playerJson, "markerRingMargin", cfg.render.player.markerRingMargin);
            cfg.render.player.markerArrowGap =
                getNum(playerJson, "markerArrowGap", cfg.render.player.markerArrowGap);
        }
        // 河流渲染（河流系统 §10）：世界线宽 widthU / 屏幕下限 minPx / 颜色 / LOD。
        if (renderJson.contains("river") && renderJson["river"].is_object()) {
            const auto& riverJson = renderJson["river"];
            cfg.render.river.widthU = getNum(riverJson, "widthU", cfg.render.river.widthU);
            cfg.render.river.minPx = getNum(riverJson, "minPx", cfg.render.river.minPx);
            cfg.render.river.minCellPx =
                getNum(riverJson, "minCellPx", cfg.render.river.minCellPx);
            const auto& colorJson = riverJson.contains("color") ? riverJson["color"] : Json();
            if (colorJson.is_array() && colorJson.size() == 3) {
                std::array<int, 3> color = cfg.render.river.color;
                bool ok = true;
                for (int i = 0; i < 3; ++i) {
                    const auto& channel = colorJson[static_cast<std::size_t>(i)];
                    if (!channel.is_number_integer()) {
                        ok = false;
                        break;
                    }
                    color[static_cast<std::size_t>(i)] = channel.get<int>();
                }
                if (ok) cfg.render.river.color = color;
            }
        }
    }

    // ---- ui（消息面板 P4）----
    if (root.contains("ui") && root["ui"].is_object()) {
        const auto& uiJson = root["ui"];
        cfg.ui.messageMaxShown = getInt(uiJson, "messageMaxShown", cfg.ui.messageMaxShown);
    }

    // ---- texts（统一文本表：data/texts.csv，2026-10）----
    // 科技 desc/detail、buff 文案模板、兵种显示名统一从本表按 key 取。
    if (root.contains("texts") && root["texts"].is_array()) {
        for (const auto& tj : root["texts"]) {
            if (!tj.is_object()) continue;
            Config::TextEntry entry;
            entry.key = getStr(tj, "key", "");
            entry.category = getStr(tj, "category", "");
            entry.tag = getStr(tj, "tag", "");
            entry.scope = getStr(tj, "scope", "");
            entry.format = getStr(tj, "format", "");
            entry.text = getStr(tj, "text", "");
            if (entry.key.empty()) {
                spdlog::warn("config texts: entry without 'key' ignored");
                continue;
            }
            cfg.texts.push_back(std::move(entry));
        }
    }

    // ---- tech（P8 科技系统：阈值门槛 + 科技表，数据驱动）----
    if (root.contains("tech") && root["tech"].is_object()) {
        const auto& techJson = root["tech"];
        cfg.tech.thresholdBase = getNum(techJson, "thresholdBase", cfg.tech.thresholdBase);
        cfg.tech.thresholdStep = getNum(techJson, "thresholdStep", cfg.tech.thresholdStep);
        cfg.tech.pointsPerCityLevel =
            getNum(techJson, "pointsPerCityLevel", cfg.tech.pointsPerCityLevel);
        cfg.tech.preferencePerLevel =
            getNum(techJson, "preferencePerLevel", cfg.tech.preferencePerLevel);
        cfg.tech.playerCandidateCount =
            getInt(techJson, "playerCandidateCount", cfg.tech.playerCandidateCount);
        if (techJson.contains("techs") && techJson["techs"].is_array()) {
            for (const auto& tj : techJson["techs"]) {
                if (!tj.is_object()) continue;
                Config::Tech::TechDef def;
                def.id = getStr(tj, "id", "");
                def.name = getStr(tj, "name", def.id);
                // 描述性文案不缓存：展示端按 id 调 techDesc/techDetail 从 texts 取。
                parseBuffGroups(tj, "levels", def.levels);
                if (tj.contains("preferenceUnits") && tj["preferenceUnits"].is_array()) {
                    for (const auto& u : tj["preferenceUnits"]) {
                        if (!u.is_string()) continue;
                        const int ui = unitIndex(u.get<std::string>());
                        if (ui >= 0) def.preferenceUnits.push_back(ui);
                    }
                }
                cfg.tech.techs.push_back(std::move(def));
            }
        }
    }

    validateConfigKeys(root);  // 键名校验（2026-08）：未知键记警告，不阻断
    std::string validationError;
    if (!cfg.validate(&validationError)) {
        spdlog::error("config validation failed: {}; using built-in defaults", validationError);
        Config fallback;
        initDefaultFactionsImpl(fallback.factions);
        return fallback;
    }
    if (loaded) *loaded = true;
    return cfg;
    } catch (const std::exception& e) {
        spdlog::error("config load failed: {}; using built-in defaults", e.what());
        Config fallback;
        initDefaultFactionsImpl(fallback.factions);
        return fallback;
    }
}

Config Config::loadFromJson(const std::string& jsonText) {
    bool loaded = false;
    return loadConfigText(jsonText, &loaded);
}

Config Config::loadFromFile(const std::string& path) {
    return loadFromFile(path, kFallbackConfigPath);
}

Config Config::loadFromFile(const std::string& path, const std::string& fallbackPath) {
    // 回退分片与回退核心配置必须同目录（A/B 各自成套，不跨目录混用）。
    const std::string fallbackDir =
        std::filesystem::path(fallbackPath).parent_path().string();
    const auto builtInDefaults = [] {
        Config cfg;
        initDefaultFactionsImpl(cfg.factions);
        return cfg;
    };
    const auto loadCandidate = [&](const std::string& candidate) -> std::pair<Config, bool> {
        Json merged;
        if (!readJsonFile(candidate, merged, "config")) return {builtInDefaults(), false};

        // A/B 都只保留核心/模拟配置；同目录的六个片段按固定顺序覆盖对应顶层段。
        // 导出时 B 及 B 的六个片段均从 A 的对应文件复制生成。
        const std::filesystem::path parent = std::filesystem::path(candidate).parent_path();
        const auto fragmentPath = [&parent](const char* name) {
            return (parent / name).string();
        };
        const std::array<std::pair<const char*, const char*>, 7> fragments = {{
            {"render", "render.jsonc"},
            {"tech", "techs.jsonc"},
            {"factions", "factions.jsonc"},
            {"weapons", "weapons.jsonc"},
            {"buildings", "buildings.jsonc"},
            {"units", "units.jsonc"},
            {"texts", "texts.jsonc"},
        }};
        for (const auto& [section, file] : fragments) {
            Json fragment;
            const std::string fragmentName = fragmentPath(file);
            bool usedDefaultFragment = false;
            if (!readJsonFile(fragmentName, fragment, "config fragment")) {
                const std::string defaultFragment =
                    (std::filesystem::path(fallbackDir) / file).string();
                if (defaultFragment == fragmentName
                    || !readJsonFile(defaultFragment, fragment, "default config fragment"))
                    continue;
                spdlog::warn("config fragment '{}' unavailable; using default '{}'", fragmentName,
                             defaultFragment);
                usedDefaultFragment = true;
            }
            // CSV 侧车（units/factions/tech）：CSV 提供必填单值列，jsonc 提供独有/可选字段。
            // CSV 与 jsonc 取自同一来源目录（A 或 B），避免把两份配置混在一起。
            const std::filesystem::path fragmentDir =
                usedDefaultFragment ? std::filesystem::path(fallbackDir) : parent;
            applyCsvSidecarForSection(section, fragment, fragmentDir, false, nullptr);
            if (!fragment.contains(section)) {
                spdlog::warn("config fragment '{}' has no '{}' section; ignored", fragmentName, section);
                continue;
            }
            for (auto it = fragment.begin(); it != fragment.end(); ++it) {
                if (!it.key().empty() && it.key()[0] == '_') continue;
                // 分片除自身段外，允许携带 buildingsCfg（建筑专属标量，规格 §8.3 要求
                // "采样次数、模拟距离等数值进 buildings.jsonc"——与建筑定义同文件最顺手）。
                // 注意：nlohmann 的 it.key() 在 C++20 下与 const char* 比较会触发
                // -Waddress（"comparison with string literal"）→ 用具名 std::string 比较。
                static const std::string kBuildingsCfgKey = "buildingsCfg";
                const bool allowedExtra =
                    (std::string(section) == "buildings" && it.key() == kBuildingsCfgKey);
                if (it.key() != section && !allowedExtra)
                    spdlog::warn("config fragment '{}' has unexpected top-level key '{}' (ignored)",
                                 fragmentName, it.key());
            }
            merged[section] = fragment[section];
        }

        bool loaded = false;
        Config cfg = loadConfigText(merged.dump(), &loaded);
        if (!loaded) return {builtInDefaults(), false};
        warnMissingConfigKeys(merged);
        loadCityIconFits(cfg);  // 城市贴图缩放/平移表外置于 data/city_icon_fits.jsonc
        return {std::move(cfg), true};
    };

    auto result = loadCandidate(path);
    if (result.second) return std::move(result.first);
    if (!fallbackPath.empty() && path != fallbackPath) {
        spdlog::warn("config file '{}' is invalid; trying release fallback '{}'", path,
                     fallbackPath);
        result = loadCandidate(fallbackPath);
        if (result.second) return std::move(result.first);
    }
    spdlog::warn("no valid external config available; using built-in defaults");
    return builtInDefaults();
}

bool Config::validateFile(const std::string& path, std::string* err) {
    Json merged;
    if (!readJsonFile(path, merged, "config")) {
        if (err) *err = "cannot read or parse config file '" + path + "'";
        return false;
    }

    const std::filesystem::path parent = std::filesystem::path(path).parent_path();
    const std::array<std::pair<const char*, const char*>, 7> fragments = {{
        {"render", "render.jsonc"},
        {"tech", "techs.jsonc"},
        {"factions", "factions.jsonc"},
        {"weapons", "weapons.jsonc"},
        {"buildings", "buildings.jsonc"},
        {"units", "units.jsonc"},
        {"texts", "texts.jsonc"},
    }};
    for (const auto& [section, file] : fragments) {
        const std::string fragmentPath = (parent / file).string();
        if (!std::filesystem::exists(fragmentPath)) continue;

        Json fragment;
        if (!readJsonFile(fragmentPath, fragment, "config fragment")) {
            if (err) *err = "cannot read or parse config fragment '" + fragmentPath + "'";
            return false;
        }
        // 严格校验：记录表分片必须带同目录 CSV 侧车（CSV 是这些列的主来源）。
        if (!applyCsvSidecarForSection(section, fragment, parent, true, err)) return false;
        if (!fragment.contains(section)) {
            if (err) *err = "config fragment '" + fragmentPath + "' has no '" + section + "' section";
            return false;
        }
        merged[section] = fragment[section];
    }

    bool loaded = false;
    const Config cfg = loadConfigText(merged.dump(), &loaded);
    if (!loaded) {
        if (err) *err = "configuration failed runtime validation";
        return false;
    }
    return cfg.validate(err);
}

// 加载外置城市贴图预计算表 data/city_icon_fits.jsonc（render.city.iconFitScale + iconFitOffsetY）。
// 文件缺失/损坏 → 保留空表（任何密铺缺 fit 时按 1 倍缩放兜底，P1.2/P1.3）。
// 注意：config.jsonc 不再含这两块；本函数仅经 loadFromFile 与交互工具调用。
void Config::loadCityIconFits(Config& c) {
    Json root;
    if (!readAssetWithDefault(kCityIconFitsPath, root, "city icon fits")) return;
    if (!root.is_object()) return;
    if (root.contains("iconFitScale") && root["iconFitScale"].is_object()) {
        c.render.city.iconFitScale.clear();
        for (auto it = root["iconFitScale"].begin(); it != root["iconFitScale"].end(); ++it) {
            if (!it.value().is_object()) continue;
            for (auto lv = it.value().begin(); lv != it.value().end(); ++lv) {
                if (!lv.value().is_number()) continue;
                int level = 0;
                try {
                    level = std::stoi(lv.key());
                } catch (...) {
                    continue;
                }
                if (level < 1 || level > 10) continue;
                c.render.city.iconFitScale[it.key()][level] = lv.value().get<double>();
            }
        }
    }
    if (root.contains("iconFitOffsetY") && root["iconFitOffsetY"].is_object()) {
        c.render.city.iconFitOffsetY.clear();
        for (auto it = root["iconFitOffsetY"].begin(); it != root["iconFitOffsetY"].end(); ++it) {
            if (!it.value().is_array()) continue;
            for (const auto& rec : it.value()) {
                if (!rec.is_object()) continue;
                Config::Render::City::IconFitOffsetY o;
                o.iconLevel = getInt(rec, "iconLevel", 1);
                o.variant = getInt(rec, "variant", 0);
                o.value = getNum(rec, "value", 0.0);
                if (rec.contains("bases") && rec["bases"].is_array())
                    for (const auto& b : rec["bases"])
                        if (b.is_number()) o.bases.push_back(b.get<int>());
                c.render.city.iconFitOffsetY[it.key()].push_back(std::move(o));
            }
        }
    }
}

bool Config::validate(std::string* err) const {
    const auto fail = [err](const std::string& message) {
        if (err) *err = message;
        return false;
    };
    const auto finite = [](double value) { return std::isfinite(value); };
    const auto positive = [&](double value) { return finite(value) && value > 0.0; };
    const auto nonNegative = [&](double value) { return finite(value) && value >= 0.0; };
    const auto unitInterval = [&](double value) {
        return finite(value) && value >= 0.0 && value <= 1.0;
    };

    if (map.width <= 0 || map.height <= 0 || map.blockSize <= 0 || map.panelWidth < 0
        || map.capitalMinDistance < 0
        || !nonNegative(map.cityTerrainWeight.land)
        || !nonNegative(map.cityTerrainWeight.mountain)
        || !nonNegative(map.cityTerrainWeight.swamp)
        || !nonNegative(map.forceCoastRangeMultiplier)
        || !nonNegative(map.forceCoastStrengthMultiplier))
        return fail("map dimensions or numeric range invalid");
    if (!positive(map.noiseGen.featureCount) || map.noiseGen.octaves < 1
        || map.noiseGen.octaves > 8 || !finite(map.noiseGen.lacunarity)
        || map.noiseGen.lacunarity < 1.0 || map.noiseGen.lacunarity > 8.0
        || !positive(map.noiseGen.gain) || map.noiseGen.gain > 1.0)
        return fail("map.noiseGen numeric range invalid");
    if (!nonNegative(map.mountainGen.ridgeWeight) || map.mountainGen.ridgeSmoothPasses < 0
        || map.mountainGen.ridgeSmoothPasses > 8)
        return fail("map.mountainGen numeric range invalid");
    if (!nonNegative(map.swampGen.riverWeight) || !nonNegative(map.swampGen.seaWeight)
        || !nonNegative(map.swampGen.lowWeight) || !nonNegative(map.swampGen.flatWeight)
        || !positive(map.swampGen.riverRangeU) || !positive(map.swampGen.seaRangeU)
        || !nonNegative(map.swampGen.mountainWeight) || !positive(map.swampGen.mountainRangeU)
        || !positive(map.swampGen.slopeScale)
        || !positive(map.swampGen.patchScale) || !nonNegative(map.swampGen.environmentWeight))
        return fail("map.swampGen numeric range invalid");
    bool validTiling = false;
    for (int i = 0; i < kTilingTypeCount; ++i)
        if (map.tiling == tilingName(static_cast<TilingType>(i))) validTiling = true;
    if (!validTiling) return fail("map.tiling is unknown");

    if (!positive(army.baseSpeed) || !positive(army.baseSize)
        || !nonNegative(army.bounceJitterRangeRad) || !finite(army.spawnAngleStep))
        return fail("army numeric range invalid");
    if (!unitInterval(sea.initialGoSeaProbability) || !nonNegative(sea.goSeaIncrease)
        || !nonNegative(sea.goSeaChanceConst) || !positive(sea.goSeaChanceDenominator)
        || !positive(sea.seaSpeedMult))
        return fail("sea numeric range invalid");
    if (!unitInterval(terrain.mountain.enterChance) || !positive(terrain.mountain.speedMult)
        || !positive(terrain.mountain.projectileLifespanCostMult)
        || !positive(terrain.swamp.speedMultFast) || !positive(terrain.swamp.speedMultSlow)
        || !positive(terrain.swamp.speedThresholdMult))
        return fail("terrain numeric range invalid");
    if (!unitInterval(river.crossChance)) return fail("river.crossChance must be in [0,1]");
    if (!nonNegative(river.crossAngleJitterRad))
        return fail("river.crossAngleJitterRad must be finite and >= 0");
    if (!finite(river.gen.gradientWeight) || !finite(river.gen.mouthWeight) ||
        river.gen.maxStepsPerRiver < 0 || river.gen.sourceRetryPerRiver < 0)
        return fail("river.gen numeric range invalid");
    // 二期反馈：梯度裁剪与平滑。0 <= gmin <= gmax；smoothScale > 0（=0 会让中心差分除零）。
    if (!nonNegative(river.gen.gmin) || !nonNegative(river.gen.gmax) ||
        river.gen.gmin > river.gen.gmax || !positive(river.gen.gradientSmoothScale) ||
        !nonNegative(river.gen.mountainSourceWeight))
        return fail("river.gen gradient clip/smooth range invalid");
    // 盟友边界闸门：c、η 有限且 >= 0；h 有限且 > 0（否则一 tick 即报警/永不报警）。
    if (!nonNegative(allyGate.leakPerCell) || !nonNegative(allyGate.tolerancePerCell)
        || !positive(allyGate.alarmThreshold))
        return fail("allyGate numeric range invalid");

    // 建筑定义（规格 §5）：未知 placement id 直接失败（不静默回退）；数值域与引用校验。
    if (!buildingsCfg.unknownPlacements.empty())
        return fail("unknown building placement strategy '" + buildingsCfg.unknownPlacements.front()
                    + "'");
    if (buildingsCfg.queueLimit <= 0 || buildingsCfg.placementSampleCount <= 0
        || buildingsCfg.facingSampleCount <= 0 || buildingsCfg.directionSimDistance <= 0)
        return fail("buildingsCfg numeric range invalid");
    for (int t = 0; t < kBuildingTypeCount; ++t) {
        const Building& def = buildings[static_cast<size_t>(t)];
        const std::string name = buildingTypeName(static_cast<BuildingType>(t));
        if (def.type != static_cast<BuildingType>(t))
            return fail("building '" + name + "' type field mismatches its index");
        if (!nonNegative(def.cost) || !positive(def.scale) || !finite(def.yOffset)
            || def.aiEnabled < 0 || def.aiEnabled > 1 || !finite(def.aiPreference)
            || !nonNegative(def.arrowRadius))
            return fail("building '" + name + "' numeric range invalid");
        if (!def.weapon.empty() && weaponIndex(def.weapon) < 0)
            return fail("building '" + name + "' weapon profile '" + def.weapon
                        + "' is not defined in weapons");
        // 需方向的建筑必须有放置策略可依；无策略且开启 AI 时无意义（配置错误早暴露）。
        if (def.aiEnabled != 0 && def.placement == PlacementStrategy::none)
            return fail("building '" + name + "' has aiEnabled but no placement strategy");
    }
    // 武器 profile 表：id 非空且唯一；周期动作的参数域同旧兵种射弹字段。
    if (weapons.empty()) return fail("weapons table is empty");
    for (size_t i = 0; i < weapons.size(); ++i) {
        const auto& w = weapons[static_cast<size_t>(i)];
        if (w.id.empty()) return fail("weapon id must not be empty");
        for (size_t j = i + 1; j < weapons.size(); ++j)
            if (weapons[j].id == w.id) return fail("duplicate weapon id '" + w.id + "'");
        if (w.periodTicks < 0 || !nonNegative(w.bulletSpeed) || !nonNegative(w.bulletSpeedJitter)
            || w.bulletCount <= 0 || w.bulletLifespanTicks < 0 || !positive(w.bulletSize)
            || !nonNegative(w.bulletSpreadPIFrac) || !nonNegative(w.bulletSpreadJitterFrac))
            return fail("weapon '" + w.id + "' numeric range invalid");
        if (w.periodic != PeriodicAction::none && w.periodTicks <= 0)
            return fail("periodic weapon '" + w.id + "' must have positive periodTicks");
        if (w.periodic != PeriodicAction::none && w.bulletLifespanTicks <= 0)
            return fail("periodic weapon '" + w.id + "' must have positive bullet lifespan");
    }
    for (const auto& u : units) {
        if (!positive(u.cost) || !positive(u.speedMult) || !positive(u.sizeMult)
            || !nonNegative(u.bounceMult) || !positive(u.visualRadius)
            || !nonNegative(u.mountainEnterMult) || !nonNegative(u.riverCrossMult))
            return fail("unit numeric range invalid");
        if (!u.weapon.empty() && weaponIndex(u.weapon) < 0)
            return fail("unit weapon profile '" + u.weapon + "' is not defined in weapons");
    }

    if (factions.size() < 2 || factions.size() > static_cast<size_t>(kMaxFactionCount))
        return fail("factions count out of range");
    for (size_t i = 0; i < factions.size(); ++i) {
        const auto& f = factions[static_cast<size_t>(i)];
        if (f.id != static_cast<int>(i)) return fail("faction ids must match their indexes");
        if (f.name.empty() || f.nameColors.empty()) return fail("faction name is incomplete");
        for (const auto& source : f.nameColors)
            if (source != "primary" && source != "secondary")
                return fail("faction name color source is invalid");
        for (int channel : f.color)
            if (channel < 0 || channel > 255) return fail("faction color out of range");
        for (int channel : f.secondary)
            if (channel < 0 || channel > 255) return fail("faction secondary color out of range");
        for (double preference : f.unitPreference)
            if (!positive(preference)) return fail("unit preference must be positive");
        std::array<double, kArmyTypeCount> freeArmyChanceByType{};
        for (const auto& buff : f.buffs) {
            if (!finite(buff.magnitude) || buff.param < -1 || buff.param >= kArmyTypeCount)
                return fail("faction buff is invalid");
            if ((buff.type == BuffType::FreeArmyChance && buff.param < 0)
                || (buff.type == BuffType::BombExplosionRadiusAdd
                    && buff.param != static_cast<int>(ArmyType::bomb))
                || (buff.type == BuffType::MineExplosionRadiusAdd
                    && buff.param != static_cast<int>(ArmyType::mine)))
                return fail("faction buff param is invalid");
            if (buff.type == BuffType::FreeArmyChance
                && (buff.magnitude < 0.0 || buff.magnitude > 1.0))
                return fail("faction free army chance is invalid");
            if (buff.type == BuffType::FreeArmyChance) {
                freeArmyChanceByType[static_cast<size_t>(buff.param)] += buff.magnitude;
            }
        }
        for (double chance : freeArmyChanceByType)
            if (!unitInterval(chance)) return fail("faction free army chance is invalid");
        if (!positive(f.speedMultAll) || !positive(f.seaMult) || !nonNegative(f.bounceMultAll)
            || !positive(f.pioneerSpeedMult) || f.extraLaserBeams < 0
            || !positive(f.laserDurationMult) || !positive(f.laserLengthMult)
            || !nonNegative(f.bombRadiusBonus) || !nonNegative(f.mineTriggerBombRadiusBonus)
            || !nonNegative(f.freeArmyChance))
            return fail("faction numeric range invalid");
    }

    if (effect.bomb.lifetimeTicks <= 0 || effect.bomb.conquerEveryTicks <= 0
        || !positive(effect.bomb.expansionRate) || !positive(effect.bomb.baseRadius)
        || !positive(effect.mine.radius)
        || effect.mine.armTicks < 0 || effect.mine.checkEveryTicks <= 0
        || effect.mine.timeoutTicks <= 0 || !positive(effect.mine.triggerRadius)
        || !positive(effect.mine.triggerBombRadius) || effect.laser.durationTicks <= 0
        || !positive(effect.laser.length) || effect.laser.extendPerTick < 0
        || !nonNegative(effect.laser.killExtraRadius) || !nonNegative(effect.laser.beamSpreadPIFrac))
        return fail("effect numeric range invalid");
    if (projectile.drawSize <= 0) return fail("projectile numeric range invalid");
    if (!nonNegative(economy.initialEconomy) || !nonNegative(economy.perLandIncome)
        || !nonNegative(economy.cityBaseMult) || !finite(economy.capitalBase))
        return fail("economy numeric range invalid");
    if (!nonNegative(capital.relocationDelayTicks) || !positive(sim.tickRate)
        || sim.maxArmyGuard <= 0)
        return fail("capital or simulation numeric range invalid");
    if (render.windowWidth <= 0 || render.windowHeight <= 0 || render.armyDrawSize <= 0
        || !finite(render.tileMix.primary)
        || !finite(render.tileMix.secondary) || !finite(render.tileMix.white)
        || !nonNegative(render.tileMix.variation) || render.tileMix.primary < 0.0
        || render.tileMix.secondary < 0.0 || render.tileMix.white < 0.0
        || !positive(render.city.lineMinCellPx) || !positive(render.city.lineThickness)
        || !unitInterval(render.city.lineDarken) || !unitInterval(render.city.iconDarken)
        || !unitInterval(render.city.mix.primary) || !unitInterval(render.city.mix.secondary)
        || !unitInterval(render.city.mix.black)
        || !unitInterval(render.city.spawnArrow.primary)
        || !unitInterval(render.city.spawnArrow.secondary)
        || !unitInterval(render.city.spawnArrow.black)
        || !positive(render.city.spawnArrow.areaDivisor) || render.capital.minIconSizePx <= 0
        || !positive(render.capital.lineThickness) || !unitInterval(render.capital.designatedAlpha))
        return fail("render numeric range invalid");
    if (render.mountain.sourceWidth <= 0 || render.mountain.sourceHeight <= 0
        || !positive(render.mountain.strokeWidthPx) || !positive(render.mountain.areaReference)
        || render.mountain.segments.empty()
        || !unitInterval(render.mountain.colorDarken))
        return fail("render mountain numeric range invalid");
    for (const auto& segment : render.mountain.segments) {
        for (double point : segment)
            if (!finite(point)) return fail("render mountain segment is invalid");
        if (segment[0] < 0.0 || segment[0] > render.mountain.sourceWidth ||
            segment[2] < 0.0 || segment[2] > render.mountain.sourceWidth ||
            segment[1] < 0.0 || segment[1] > render.mountain.sourceHeight ||
            segment[3] < 0.0 || segment[3] > render.mountain.sourceHeight)
            return fail("render mountain segment is outside source image");
    }
    if (!nonNegative(render.swamp.amplitudeU) || !positive(render.swamp.periodU)
        || !positive(render.swamp.spacingU) || !positive(render.swamp.strokeWidthU)
        || !unitInterval(render.swamp.colorDarken) || !nonNegative(render.swamp.minCellPx)
        || render.swamp.samplesPerPeriod < 2 || render.swamp.maxLinesPerCell <= 0)
        return fail("render.swamp numeric range invalid");
    if (!nonNegative(render.sea.amplitudeU) || !positive(render.sea.periodU)
        || !positive(render.sea.spacingU) || !positive(render.sea.strokeWidthU)
        || !nonNegative(render.sea.phaseAmplitudeRad)
        || !nonNegative(render.sea.phaseFrequencyPerTick) || !finite(render.sea.phaseOffsetRad)
        || !nonNegative(render.sea.bobAmplitudeU)
        || !nonNegative(render.sea.bobFrequencyPerTick) || !finite(render.sea.bobPhaseRad)
        || !positive(render.sea.lengthMinU) || !positive(render.sea.lengthMaxU)
        || render.sea.lengthMaxU < render.sea.lengthMinU
        || !nonNegative(render.sea.gapU) || !nonNegative(render.sea.rowJitterU)
        || !positive(render.sea.endFadeU)
        || !unitInterval(render.sea.opacityMin) || !unitInterval(render.sea.opacityMax)
        || render.sea.opacityMin > render.sea.opacityMax
        || !nonNegative(render.sea.phaseOffsetJitterRad)
        || !nonNegative(render.sea.bobPhaseJitterRad)
        || !nonNegative(render.sea.minCellPx) || render.sea.samplesPerPeriod < 2
        || render.sea.color[0] < 0 || render.sea.color[0] > 255 || render.sea.color[1] < 0
        || render.sea.color[1] > 255 || render.sea.color[2] < 0 || render.sea.color[2] > 255)
        return fail("render.sea numeric range invalid");
    if (!positive(render.player.hoverCityRadius) || !unitInterval(render.player.markerAlpha)
        || !finite(render.player.markerRotateSpeed) || !nonNegative(render.player.markerRingMargin)
        || !nonNegative(render.player.markerArrowGap) || ui.messageMaxShown <= 0)
        return fail("render.player or ui numeric range invalid");
    if (!positive(render.river.widthU) || !nonNegative(render.river.minPx) ||
        !nonNegative(render.river.minCellPx) ||
        render.river.color[0] < 0 || render.river.color[0] > 255 || render.river.color[1] < 0 ||
        render.river.color[1] > 255 || render.river.color[2] < 0 || render.river.color[2] > 255)
        return fail("render.river numeric range invalid");
    if (!unitInterval(render.building.ghostAlpha) || render.building.dir.empty())
        return fail("render.building numeric range invalid");

    const auto validateSet = [&](const City::TilingSet& set, const char* name) {
        if (set.levels.empty() || set.shapeLevelIndex.size() != set.shapes.size())
            return fail(std::string(name) + " shape table is incomplete");
        for (double level : set.levels)
            if (!positive(level)) return fail(std::string(name) + " level is invalid");
        for (size_t i = 0; i < set.shapes.size(); ++i) {
            const int li = set.shapeLevelIndex[i];
            if (li < 0 || li >= static_cast<int>(set.levels.size()) || set.shapes[i].cells.empty())
                return fail(std::string(name) + " shape index is invalid");
            for (const auto& cell : set.shapes[i].cells)
                if (!finite(cell.dx) || !finite(cell.dy))
                    return fail(std::string(name) + " shape cell is invalid");
        }
        if (!set.iconLevels.empty() && set.iconLevels.size() != set.levels.size())
            return fail(std::string(name) + " iconLevels size mismatch");
        for (int level : set.iconLevels)
            if (level < 1 || level > 10) return fail(std::string(name) + " icon level invalid");
        return true;
    };
    // 全密铺统一校验（0/1/2 的报错标签 = "city." + tilingName，与旧 "city.square/hex/tri" 一致）。
    for (int i = 0; i < kTilingTypeCount; ++i) {
        const std::string label = std::string("city.") + tilingName(static_cast<TilingType>(i));
        if (!validateSet(city.sets[static_cast<size_t>(i)], label.c_str())) return false;
    }
    if (!nonNegative(city.levelIncomeExponent) || !positive(city.levelRankExponent))
        return fail("city exponent invalid");
    if (!positive(tech.thresholdBase) || !positive(tech.thresholdStep)
        || !nonNegative(tech.pointsPerCityLevel) || !nonNegative(tech.preferencePerLevel)
        || tech.playerCandidateCount <= 0)
        return fail("tech numeric range invalid");
    // 统一文本表（2026-10）：第一遍只做行内自洽——key 唯一，且是 category.<名字>.<tag>[.<scope>]
    // 三段或四段（category/tag/scope 列与 key 各段互相对得上），文本非空；
    // 第二遍读完后做 §4 双向校验。文本表缺省（程序化/内联 JSON）时按需检查自动跳过。
    std::vector<std::string> textKeys;
    std::vector<std::string> textNames;  // 与 texts 同序的 key 第 2 段（§4 名字来源校验用）
    for (const auto& entry : texts) {
        if (entry.key.empty() || entry.category.empty() || entry.tag.empty() || entry.text.empty())
            return fail("texts entry is incomplete (key/category/tag/text required)");
        if (std::find(textKeys.begin(), textKeys.end(), entry.key) != textKeys.end())
            return fail("texts keys must be unique: " + entry.key);
        textKeys.push_back(entry.key);
        // 按 '.' 切段：3 段 = 无 scope（通用），4 段 = 带 scope（科技级别号）。
        std::vector<std::string> segs;
        for (size_t begin = 0; begin <= entry.key.size();) {
            const size_t dot = entry.key.find('.', begin);
            const size_t end = dot == std::string::npos ? entry.key.size() : dot;
            segs.push_back(entry.key.substr(begin, end - begin));
            if (dot == std::string::npos) break;
            begin = dot + 1;
        }
        if (segs.size() != 3 && segs.size() != 4)
            return fail("texts key '" + entry.key + "' must be category.<name>.<tag>[.<scope>]");
        if (segs[0] != entry.category || segs[1].empty() || segs[2] != entry.tag)
            return fail("texts key '" + entry.key + "' must be category.<name>.<tag>[.<scope>]");
        const std::string keyScope = segs.size() == 4 ? segs[3] : std::string();
        if (keyScope != entry.scope)
            return fail("texts key '" + entry.key + "' and column 'scope' disagree");
        if (segs.size() == 4 && keyScope.empty())
            return fail("texts key '" + entry.key + "' has an empty scope segment");
        textNames.push_back(segs[1]);
    }
    std::vector<std::string> techIds;
    for (const auto& def : tech.techs) {
        if (def.id.empty() || def.levels.empty()
            || std::find(techIds.begin(), techIds.end(), def.id) != techIds.end())
            return fail("tech ids must be non-empty and unique");
        techIds.push_back(def.id);
        if (text("tech." + def.id + ".desc") == nullptr)
            return fail("tech '" + def.id + "' has no texts key tech." + def.id + ".desc");
        for (const auto& level : def.levels) {
            if (level.empty()) return fail("tech level must have at least one effect");
            for (const auto& effect : level) {
                if (!finite(effect.magnitude) || effect.param < -1
                    || effect.param >= kArmyTypeCount)
                    return fail("tech level is invalid");
                if (effect.type == BuffType::FreeArmyChance
                    && (effect.param < 0 || effect.magnitude < 0.0 || effect.magnitude > 1.0))
                    return fail("tech free army chance is invalid");
                const std::string templateKey = "buff." + buffTypeName(effect.type) + ".template";
                if (text(templateKey) == nullptr)
                    return fail("tech '" + def.id + "' has no texts key " + templateKey);
            }
        }
        for (int unit : def.preferenceUnits)
            if (unit < 0 || unit >= kArmyTypeCount) return fail("tech preference unit invalid");
    }
    // §4 双向校验（2026-10）：category 必须在注册表里、tag 必须属于该 category、name 必须来自
    // 该 category 的唯一名字来源（tech id / BuffType / ArmyType）。孤儿文案——删了科技却留下
    // `tech.<旧id>.desc`、把 BuffType 名字写错——在这里失败，而不是静默通过。
    for (size_t i = 0; i < texts.size(); ++i) {
        const auto& entry = texts[i];
        const TextCategorySpec* spec = textCategorySpec(entry.category);
        if (spec == nullptr)
            return fail("texts key '" + entry.key + "' has unknown category '" + entry.category + "'");
        if (std::find(spec->tags.begin(), spec->tags.end(), entry.tag) == spec->tags.end())
            return fail("texts key '" + entry.key + "' has unknown tag '" + entry.tag
                        + "' for category '" + entry.category + "'");
        if (!textNameKnown(entry.category, textNames[i], techIds))
            return fail("texts key '" + entry.key + "' is orphan: no " + entry.category + " named '"
                        + textNames[i] + "'");
        // scope（§2）：只有科技有"级"概念；取值必须是 1..该科技级数。
        if (!entry.scope.empty()) {
            if (entry.category != "tech")
                return fail("texts key '" + entry.key + "' uses scope but category '"
                            + entry.category + "' has no scope domain");
            const bool numeric =
                std::all_of(entry.scope.begin(), entry.scope.end(),
                            [](unsigned char c) { return std::isdigit(c) != 0; });
            if (!numeric)
                return fail("texts key '" + entry.key + "' has non-numeric scope '"
                            + entry.scope + "'");
            const int index = tech.techIndex(textNames[i]);
            const int maxLevel =
                index >= 0 ? static_cast<int>(tech.techs[static_cast<size_t>(index)].levels.size())
                           : 0;
            const int scope = std::atoi(entry.scope.c_str());
            if (scope <= 0 || scope > maxLevel)
                return fail("texts key '" + entry.key + "' scope " + entry.scope
                            + " is outside tech level range 1.." + std::to_string(maxLevel));
        }
        // 数值格式（§3）：format 列只对 buff 行有意义；原语必须存在；`none` 不能再带 `{value}`。
        if (!entry.format.empty()) {
            if (entry.category != "buff") {
                spdlog::warn("texts key '{}': 'format' only applies to category=buff; ignored",
                             entry.key);
            } else {
                if (!formatSpecKnown(entry.format))
                    return fail("texts key '" + entry.key + "' has unknown format spec '"
                                + entry.format + "'");
                if (entry.format == "none" && entry.text.find("{value}") != std::string::npos)
                    return fail("texts key '" + entry.key
                                + "' uses format 'none' but template has {value}");
            }
        }
        // 模板类条目（buff template / tech effects）做静态校验：括号配对 + 行内 spec 合法。
        // desc/detail 是给人读的普通句子，不做模板校验（正文里的花括号按字面处理）。
        if (entry.tag == "template" || entry.tag == "effects") {
            std::string templateError;
            if (!templateValid(entry.text, &templateError))
                return fail("texts key '" + entry.key + "': " + templateError);
        }
    }
    // 提供文本表时兵种显示名必须齐全（统计面板 + buff 模板 {unit} 共用）。
    if (!texts.empty()) {
        for (int t = 0; t < kArmyTypeCount; ++t) {
            const std::string key = "unit." + unitName(t) + ".displayName";
            if (text(key) == nullptr) return fail("texts missing key " + key);
        }
    }

    for (const auto& [tiling, levels] : render.city.iconFitScale) {
        bool known = false;
        for (int i = 0; i < kTilingTypeCount; ++i)
            if (tiling == tilingName(static_cast<TilingType>(i))) known = true;
        if (!known) return fail("unknown city icon fit tiling");
        for (const auto& [level, value] : levels)
            if (level < 1 || level > 10 || !positive(value)) return fail("city icon fit is invalid");
    }
    for (const auto& [tiling, offsets] : render.city.iconFitOffsetY) {
        bool known = false;
        for (int i = 0; i < kTilingTypeCount; ++i)
            if (tiling == tilingName(static_cast<TilingType>(i))) known = true;
        if (!known) return fail("unknown city icon offset tiling");
        for (const auto& offset : offsets) {
            if (offset.iconLevel < 1 || offset.iconLevel > 10 || offset.variant < 0
                || !finite(offset.value))
                return fail("city icon offset is invalid");
            for (int base : offset.bases)
                if (base < 0 || base >= 32) return fail("city icon offset base is invalid");
        }
    }
    return true;
}

std::string Config::toJson() const {
    Json j;
    j["map"] = {{"blockSize", map.blockSize},
                {"panelWidth", map.panelWidth},
                {"capitalMinDistance", map.capitalMinDistance},
                {"cityTerrainWeight",
                 {{"land", map.cityTerrainWeight.land},
                  {"mountain", map.cityTerrainWeight.mountain},
                  {"swamp", map.cityTerrainWeight.swamp}}},
                {"noiseGen",
                 {{"featureCount", map.noiseGen.featureCount}, {"octaves", map.noiseGen.octaves},
                  {"lacunarity", map.noiseGen.lacunarity}, {"gain", map.noiseGen.gain}}},
                {"mountainGen",
                 {{"ridgeWeight", map.mountainGen.ridgeWeight},
                  {"ridgeSmoothPasses", map.mountainGen.ridgeSmoothPasses}}},
                {"swampGen",
                 {{"riverWeight", map.swampGen.riverWeight},
                  {"seaWeight", map.swampGen.seaWeight},
                  {"lowWeight", map.swampGen.lowWeight},
                  {"flatWeight", map.swampGen.flatWeight},
                  {"mountainWeight", map.swampGen.mountainWeight},
                  {"riverRangeU", map.swampGen.riverRangeU},
                  {"seaRangeU", map.swampGen.seaRangeU},
                  {"mountainRangeU", map.swampGen.mountainRangeU},
                  {"slopeScale", map.swampGen.slopeScale},
                  {"patchScale", map.swampGen.patchScale},
                  {"environmentWeight", map.swampGen.environmentWeight}}},
                {"forceCoastRangeMultiplier", map.forceCoastRangeMultiplier},
                {"forceCoastStrengthMultiplier", map.forceCoastStrengthMultiplier},
                {"tiling", map.tiling}};

    j["army"] = {{"baseSpeed", army.baseSpeed},
                  {"baseSize", army.baseSize},
                  {"bounceJitterRangeRad", army.bounceJitterRangeRad},
                  {"spawnAngleStep", army.spawnAngleStep}};

    j["sea"] = {{"initialGoSeaProbability", sea.initialGoSeaProbability},
                {"goSeaIncrease", sea.goSeaIncrease},
                {"goSeaChanceConst", sea.goSeaChanceConst},
                {"goSeaChanceDenominator", sea.goSeaChanceDenominator},
                {"seaSpeedMult", sea.seaSpeedMult}};

    j["terrain"] = {
        {"mountain",
         {{"enterChance", terrain.mountain.enterChance},
          {"speedMult", terrain.mountain.speedMult},
          {"projectileLifespanCostMult", terrain.mountain.projectileLifespanCostMult}}},
        {"swamp",
         {{"speedMultFast", terrain.swamp.speedMultFast},
          {"speedMultSlow", terrain.swamp.speedMultSlow},
          {"speedThresholdMult", terrain.swamp.speedThresholdMult}}}};

    j["river"] = {{"crossChance", river.crossChance},
                  {"crossAngleJitterRad", river.crossAngleJitterRad},
                  {"gen",
                   {{"gradientWeight", river.gen.gradientWeight},
                    {"flowDownhill", river.gen.flowDownhill},
                    {"mouthWeight", river.gen.mouthWeight},
                    {"gmin", river.gen.gmin},
                    {"gmax", river.gen.gmax},
                    {"gradientSmoothScale", river.gen.gradientSmoothScale},
                    {"mountainSourceWeight", river.gen.mountainSourceWeight},
                    {"maxStepsPerRiver", river.gen.maxStepsPerRiver},
                    {"sourceRetryPerRiver", river.gen.sourceRetryPerRiver}}}};

    j["allyGate"] = {{"leakPerCell", allyGate.leakPerCell},
                     {"tolerancePerCell", allyGate.tolerancePerCell},
                     {"alarmThreshold", allyGate.alarmThreshold}};

    // 建筑定义（与 loadConfigText 的 buildings 解析对称）。
    j["buildings"] = Json::array();
    for (int t = 0; t < kBuildingTypeCount; ++t) {
        const Building& def = buildings[static_cast<size_t>(t)];
        Json onDestroy = Json::array();
        for (DeathEffect de : def.onDestroy) onDestroy.push_back(deathEffectName(de));
        j["buildings"].push_back({{"type", buildingTypeName(static_cast<BuildingType>(t))},
                                  {"cost", def.cost},
                                  {"scale", def.scale},
                                  {"yOffset", def.yOffset},
                                  {"aiEnabled", def.aiEnabled != 0},
                                  {"aiPreference", def.aiPreference},
                                  {"arrowRadius", def.arrowRadius},
                                  {"needsFacing", def.needsFacing},
                                  {"requiresCoastal", def.requiresCoastal},
                                  {"turnToFacing", def.turnToFacing},
                                  {"weapon", def.weapon},
                                  {"onDestroy", std::move(onDestroy)},
                                  {"placement", placementStrategyName(def.placement)}});
    }
    j["buildingsCfg"] = {{"queueLimit", buildingsCfg.queueLimit},
                         {"placementSampleCount", buildingsCfg.placementSampleCount},
                         {"facingSampleCount", buildingsCfg.facingSampleCount},
                         {"directionSimDistance", buildingsCfg.directionSimDistance}};

    // 武器 profile 表（与 units 的 weapon 引用对称；键与 loadConfigText 的 weapons 解析一致）。
    j["weapons"] = Json::array();
    for (const auto& w : weapons) {
        j["weapons"].push_back({{"id", w.id},
                                {"periodic", periodicName(w.periodic)},
                                {"periodTicks", w.periodTicks},
                                {"bulletSpeed", w.bulletSpeed},
                                {"bulletSpeedJitter", w.bulletSpeedJitter},
                                {"bulletCount", w.bulletCount},
                                {"bulletLifespanTicks", w.bulletLifespanTicks},
                                {"bulletSize", w.bulletSize},
                                {"bulletSpreadPIFrac", w.bulletSpreadPIFrac},
                                {"bulletSpreadJitterFrac", w.bulletSpreadJitterFrac}});
    }

    j["units"] = Json::array();
    for (int i = 0; i < kArmyTypeCount; ++i) {
        j["units"].push_back({{"type", unitName(i)},
                              {"cost", units[static_cast<size_t>(i)].cost},
                              {"speedMult", units[static_cast<size_t>(i)].speedMult},
                              {"sizeMult", units[static_cast<size_t>(i)].sizeMult},
                              {"bounceMult", units[static_cast<size_t>(i)].bounceMult},
                              {"visualRadius", units[static_cast<size_t>(i)].visualRadius},
                              {"mountainEnterMult", units[static_cast<size_t>(i)].mountainEnterMult},
                              {"mountainNoSlow", units[static_cast<size_t>(i)].mountainNoSlow},
                              {"deathEffect", deathEffectName(units[static_cast<size_t>(i)].deathEffect)},
                              {"weapon", units[static_cast<size_t>(i)].weapon},
                              {"riverCrossMult", units[static_cast<size_t>(i)].riverCrossMult}});
    }

    // buff param 序列化：<0 → "all"；合法兵种 → 名称；越界 → 保留数值。
    // 若越界也写 unitName() 会得到 "?"，读回按未知名处理 → 往返不对称（T2 修复）。
    const auto paramJson = [](int param) -> Json {
        if (param < 0) return "all";
        if (param < kArmyTypeCount) return unitName(param);
        return param;
    };
    j["factions"] = Json::array();
    for (const auto& f : factions) {
        Json fj;
        fj["id"] = f.id;
        fj["name"] = f.name;
        fj["description"] = f.description;
        fj["nameColors"] = f.nameColors;
        fj["color"] = {f.color[0], f.color[1], f.color[2]};
        fj["secondary"] = {f.secondary[0], f.secondary[1], f.secondary[2]};
        Json up;
        for (int i = 0; i < kArmyTypeCount; ++i)
            up[unitName(i)] = f.unitPreference[static_cast<size_t>(i)];
        fj["unitPreference"] = std::move(up);
        Json buffsJ = Json::array();
        for (const auto& buff : f.buffs)
            buffsJ.push_back({{"type", buffTypeName(buff.type)},
                              {"param", paramJson(buff.param)},
                              {"magnitude", buff.magnitude}});
        fj["buffs"] = std::move(buffsJ);
        j["factions"].push_back(std::move(fj));
    }

    j["effect"]["bomb"] = {{"lifetimeTicks", effect.bomb.lifetimeTicks},
                            {"conquerEveryTicks", effect.bomb.conquerEveryTicks},
                            {"expansionRate", effect.bomb.expansionRate},
                            {"baseRadius", effect.bomb.baseRadius}};
    j["effect"]["mine"] = {{"radius", effect.mine.radius},
                            {"armTicks", effect.mine.armTicks},
                            {"checkEveryTicks", effect.mine.checkEveryTicks},
                            {"timeoutTicks", effect.mine.timeoutTicks},
                            {"triggerRadius", effect.mine.triggerRadius},
                            {"triggerBombRadius", effect.mine.triggerBombRadius}};
    j["effect"]["laser"] = {{"durationTicks", effect.laser.durationTicks},
                            {"length", effect.laser.length},
                            {"extendPerTick", effect.laser.extendPerTick},
                            {"killExtraRadius", effect.laser.killExtraRadius},
                            {"beamSpreadPIFrac", effect.laser.beamSpreadPIFrac}};

    j["projectile"] = {{"drawSize", projectile.drawSize}};

    j["economy"] = {{"initialEconomy", economy.initialEconomy},
                    {"perLandIncome", economy.perLandIncome},
                    {"cityBaseMult", economy.cityBaseMult},
                    {"capitalBase", economy.capitalBase}};

    // P1.2：所有密铺形状统一以 cells=[dx,dy] 世界单位 U 偏移序列化（square 不再输出旧 w/h）。
    const auto shapeArrayJ = [](const Config::City::TilingSet& set) {
        Json shapes = Json::array();
        for (int s = 0; s < static_cast<int>(set.shapes.size()); ++s) {
            Json cells = Json::array();
            for (const auto& c : set.shapes[static_cast<size_t>(s)].cells)
                cells.push_back({c.dx, c.dy});
            int li = (s < static_cast<int>(set.shapeLevelIndex.size()))
                         ? set.shapeLevelIndex[static_cast<size_t>(s)]
                         : 0;
            if (li < 0 || li >= static_cast<int>(set.levels.size())) li = 0;  // 独立防护：未 validate 也能安全序列化
            Json shapeJ = {{"level", set.levels.empty() ? 0.0 : set.levels[static_cast<size_t>(li)]},
                           {"cells", cells}};
            if (set.shapes[static_cast<size_t>(s)].anchorBaseMask != 0)
                shapeJ["anchorBases"] = anchorMaskToBases(
                    set.shapes[static_cast<size_t>(s)].anchorBaseMask);
            shapes.push_back(std::move(shapeJ));
        }
        return shapes;
    };
    const auto tilingSetJ = [&shapeArrayJ](const Config::City::TilingSet& set) {
        Json result = Json{{"levels", set.levels}, {"shapes", shapeArrayJ(set)}};
        // 2026-08-17：贴图等级显式映射（缺省推导时不输出；与 levels 等长才输出）。
        if (!set.iconLevels.empty() && set.iconLevels.size() == set.levels.size())
            result["iconLevels"] = set.iconLevels;
        return result;
    };
    Json shapesJ = shapeArrayJ(city.sets[0]);
    // 半正/Laves 形状表统一放 city.tilings.<tilingName>；square/hex/tri 沿用下方具名键
    //（`shapes`/`hex`/`tri`）以保持文件格式不变，故此处跳过 0/1/2。
    Json tilingsJ = Json::object();
    for (int i = 0; i < kTilingTypeCount; ++i) {
        const TilingType tt = static_cast<TilingType>(i);
        if (tt == TilingType::Square || tt == TilingType::Hex || tt == TilingType::Tri) continue;
        tilingsJ[tilingName(tt)] = tilingSetJ(city.sets[static_cast<size_t>(i)]);
    }
    j["city"] = {{"levelIncomeExponent", city.levelIncomeExponent},
                 {"levelRankExponent", city.levelRankExponent},
                 {"shapes", std::move(shapesJ)},
                 {"hex", tilingSetJ(city.sets[1])},
                 {"tri", tilingSetJ(city.sets[2])},
                 {"tilings", std::move(tilingsJ)}};

    j["capital"] = {{"relocationDelayTicks", capital.relocationDelayTicks}};

    j["sim"] = {{"tickRate", sim.tickRate}, {"maxArmyGuard", sim.maxArmyGuard}};

    // P13 城市渲染常数：不再输出 iconScale（P1.2 已删除；square 也走 iconFitScale）。
    {
        Json renderJ;
        renderJ["windowWidth"] = render.windowWidth;
        renderJ["windowHeight"] = render.windowHeight;
        renderJ["armyDrawSize"] = render.armyDrawSize;
        Json mountainJ;
        mountainJ["sourceWidth"] = render.mountain.sourceWidth;
        mountainJ["sourceHeight"] = render.mountain.sourceHeight;
        mountainJ["strokeWidthPx"] = render.mountain.strokeWidthPx;
        mountainJ["areaReference"] = render.mountain.areaReference;
        mountainJ["colorDarken"] = render.mountain.colorDarken;
        mountainJ["segments"] = Json::array();
        for (const auto& segment : render.mountain.segments)
            mountainJ["segments"].push_back({segment[0], segment[1], segment[2], segment[3]});
        renderJ["mountain"] = std::move(mountainJ);
        renderJ["swamp"] = {{"amplitudeU", render.swamp.amplitudeU},
                             {"periodU", render.swamp.periodU},
                             {"spacingU", render.swamp.spacingU},
                             {"strokeWidthU", render.swamp.strokeWidthU},
                             {"colorDarken", render.swamp.colorDarken},
                             {"minCellPx", render.swamp.minCellPx},
                             {"samplesPerPeriod", render.swamp.samplesPerPeriod},
                             {"maxLinesPerCell", render.swamp.maxLinesPerCell}};
        renderJ["sea"] = {{"amplitudeU", render.sea.amplitudeU},
                          {"periodU", render.sea.periodU},
                          {"spacingU", render.sea.spacingU},
                          {"strokeWidthU", render.sea.strokeWidthU},
                          {"color", {render.sea.color[0], render.sea.color[1],
                                     render.sea.color[2]}},
                          {"phaseAmplitudeRad", render.sea.phaseAmplitudeRad},
                          {"phaseFrequencyPerTick", render.sea.phaseFrequencyPerTick},
                          {"phaseOffsetRad", render.sea.phaseOffsetRad},
                          {"bobAmplitudeU", render.sea.bobAmplitudeU},
                          {"bobFrequencyPerTick", render.sea.bobFrequencyPerTick},
                          {"bobPhaseRad", render.sea.bobPhaseRad},
                          {"lengthMinU", render.sea.lengthMinU},
                          {"lengthMaxU", render.sea.lengthMaxU},
                          {"gapU", render.sea.gapU},
                          {"rowJitterU", render.sea.rowJitterU},
                          {"endFadeU", render.sea.endFadeU},
                          {"opacityMin", render.sea.opacityMin},
                          {"opacityMax", render.sea.opacityMax},
                          {"phaseOffsetJitterRad", render.sea.phaseOffsetJitterRad},
                          {"bobPhaseJitterRad", render.sea.bobPhaseJitterRad},
                          {"minCellPx", render.sea.minCellPx},
                          {"samplesPerPeriod", render.sea.samplesPerPeriod}};
        // 双色系统（⑫）：地块格 主:副:白 混合比例。
        renderJ["tile"] = {{"primary", render.tileMix.primary},
                            {"secondary", render.tileMix.secondary},
                            {"white", render.tileMix.white},
                            {"variation", render.tileMix.variation}};

        Json cityJ;
        cityJ["lineMinCellPx"] = render.city.lineMinCellPx;
        cityJ["lineThickness"] = render.city.lineThickness;
        cityJ["lineDarken"] = render.city.lineDarken;
        cityJ["iconDarken"] = render.city.iconDarken;
        // 双色系统（⑫）：城市图标 主:副:黑 混合比例。
        cityJ["mix"] = {{"primary", render.city.mix.primary},
                        {"secondary", render.city.mix.secondary},
                        {"black", render.city.mix.black}};
        cityJ["spawnArrow"] = {{"primary", render.city.spawnArrow.primary},
                                {"secondary", render.city.spawnArrow.secondary},
                                {"black", render.city.spawnArrow.black},
                                {"areaDivisor", render.city.spawnArrow.areaDivisor}};
        // iconFitScale / iconFitOffsetY 已外置（2026-08-26）：不写回 config.jsonc。
        renderJ["city"] = std::move(cityJ);

        Json capitalJ;
        capitalJ["minIconSizePx"] = render.capital.minIconSizePx;
        capitalJ["lineThickness"] = render.capital.lineThickness;
        capitalJ["designatedAlpha"] = render.capital.designatedAlpha;
        renderJ["capital"] = std::move(capitalJ);

        renderJ["player"] = {{"hoverCityRadius", render.player.hoverCityRadius},
                              {"markerAlpha", render.player.markerAlpha},
                              {"markerRotateSpeed", render.player.markerRotateSpeed},
                              {"markerRingMargin", render.player.markerRingMargin},
                              {"markerArrowGap", render.player.markerArrowGap}};
        renderJ["river"] = {{"widthU", render.river.widthU},
                             {"color", {render.river.color[0], render.river.color[1],
                                        render.river.color[2]}},
                             {"minPx", render.river.minPx},
                             {"minCellPx", render.river.minCellPx}};

        j["render"] = std::move(renderJ);
    }

    j["ui"] = {{"messageMaxShown", ui.messageMaxShown}};

    // P8 科技：阈值门槛 + 科技表（与 loadFromJson 键对称）。
    j["tech"] = {{"thresholdBase", tech.thresholdBase},
                 {"thresholdStep", tech.thresholdStep},
                 {"pointsPerCityLevel", tech.pointsPerCityLevel},
                 {"preferencePerLevel", tech.preferencePerLevel},
                 {"playerCandidateCount", tech.playerCandidateCount}};
    Json techsJ = Json::array();
    for (const auto& t : tech.techs) {
        Json tj;
        tj["id"] = t.id;
        tj["name"] = t.name;
        Json levelsJ = Json::array();
        for (const auto& level : t.levels) {
            Json groupJ = Json::array();
            for (const auto& lv : level) {
                groupJ.push_back({{"type", buffTypeName(lv.type)},
                                  {"param", paramJson(lv.param)},
                                  {"magnitude", lv.magnitude}});
            }
            levelsJ.push_back(std::move(groupJ));
        }
        tj["levels"] = std::move(levelsJ);
        Json prefJ = Json::array();
        for (int u : t.preferenceUnits) prefJ.push_back(unitName(u));
        tj["preferenceUnits"] = std::move(prefJ);
        techsJ.push_back(std::move(tj));
    }
    j["tech"]["techs"] = std::move(techsJ);

    // 统一文本表（data/texts.csv）：随存档序列化，loadFromJson 侧按 key 重建科技 desc/detail。
    Json textsJ = Json::array();
    for (const auto& entry : texts) {
        textsJ.push_back({{"key", entry.key},
                          {"category", entry.category},
                          {"tag", entry.tag},
                          {"scope", entry.scope},
                          {"format", entry.format},
                          {"text", entry.text}});
    }
    j["texts"] = std::move(textsJ);

    return j.dump(2);
}

std::array<int, 3> Config::factionTileColor(int id, double t) const {
    // 地块格填色 = 主色:副色:白 加权平均（render.tileMix；⑫）。id 越界 → 中性灰占位。
    // 双色密铺分档（2026-08）：t∈[0,1] 渐变位置，主/副权重随 t 以 variation 为半宽对称摆动；
    // t=0.5 = 无渐变中点。权重非负夹取（variation 过大不越界）。
    std::array<int, 3> pri, sec;
    if (id < 0 || id >= static_cast<int>(factions.size())) {
        pri = {96, 96, 96};
        sec = {191, 191, 191};
    } else {
        const auto& f = factions[static_cast<size_t>(id)];
        pri = f.color;
        sec = f.secondary;
    }
    const double P = render.tileMix.primary;
    const double S = render.tileMix.secondary;
    const double W = render.tileMix.white;
    const double x = render.tileMix.variation;
    const double tt = std::clamp(t, 0.0, 1.0);
    double wp = P - x + 2.0 * x * tt;
    double ws = S + x - 2.0 * x * tt;
    if (wp < 0.0) wp = 0.0;
    if (ws < 0.0) ws = 0.0;
    return weightedMix3(pri, sec, {255, 255, 255}, wp, ws, W);
}

std::array<int, 3> Config::factionTileColor(int id) const {
    // 中点（t=0.5）＝无渐变的地块格填色（保持旧调用语义）。
    return factionTileColor(id, 0.5);
}

std::array<int, 3> Config::factionCityColor(int id) const {
    // 城市图标填色 = 主色:副色:黑 加权平均（render.city.mix；⑫）。id 越界 → 中性灰占位。
    if (id < 0 || id >= static_cast<int>(factions.size()))
        return weightedMix3({96, 96, 96}, {191, 191, 191}, {0, 0, 0},
                            render.city.mix.primary, render.city.mix.secondary,
                            render.city.mix.black);
    const auto& f = factions[static_cast<size_t>(id)];
    return weightedMix3(f.color, f.secondary, {0, 0, 0}, render.city.mix.primary,
                        render.city.mix.secondary, render.city.mix.black);
}

std::array<int, 3> Config::factionSpawnArrowColor(int id) const {
    // 产兵方向箭头 = 主色:副色:黑加权平均；id 越界沿用中性灰占位。
    if (id < 0 || id >= static_cast<int>(factions.size()))
        return weightedMix3({96, 96, 96}, {191, 191, 191}, {0, 0, 0},
                            render.city.spawnArrow.primary, render.city.spawnArrow.secondary,
                            render.city.spawnArrow.black);
    const auto& f = factions[static_cast<size_t>(id)];
    return weightedMix3(f.color, f.secondary, {0, 0, 0}, render.city.spawnArrow.primary,
                        render.city.spawnArrow.secondary, render.city.spawnArrow.black);
}

// 公开入口（M5）：只填充内置默认势力表，不构造完整 Config，避免触发 data/city_shapes.jsonc
// 等磁盘 I/O。供 Simulation 的默认势力兜底复用。
void initDefaultFactions(std::vector<Config::Faction>& v) { initDefaultFactionsImpl(v); }

// 公开入口：只填充内置武器 profile 表（不构造完整 Config、不触碰磁盘）。
void Config::initWeapons(std::vector<Config::Weapon>& v) { initDefaultWeaponsImpl(v); }

}  // namespace lw
