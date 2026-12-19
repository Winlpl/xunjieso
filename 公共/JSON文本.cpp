// 公共/JSON文本.cpp
// 旧实现曾散落在 8 个 .cpp（接口 4 份、存储/筛选器/结果/查询各 1 份），转义口径互相漂移：
// 两份只处理引号与反斜杠（控制字符原样透传 → 产生非法 JSON），其余漏 \b/\f。
// 这里统一到最完整的一套；对不含控制字符的文本（文件名/路径/字段值的常态）输出逐字节不变。
#include "JSON文本.h"

#include <cstdio>

namespace 迅捷搜::公共 {

std::string JSON转义(std::string_view 文本) {
    std::string 输出;
    输出.reserve(文本.size() + 8);
    for (const char 字符 : 文本) {
        switch (字符) {
            case '"': 输出 += "\\\""; break;
            case '\\': 输出 += "\\\\"; break;
            case '\b': 输出 += "\\b"; break;
            case '\f': 输出 += "\\f"; break;
            case '\n': 输出 += "\\n"; break;
            case '\r': 输出 += "\\r"; break;
            case '\t': 输出 += "\\t"; break;
            default:
                if (static_cast<unsigned char>(字符) < 0x20) {
                    char 缓冲[7] = {};
                    std::snprintf(缓冲, sizeof(缓冲), "\\u%04x",
                                  static_cast<unsigned>(static_cast<unsigned char>(字符)));
                    输出 += 缓冲;
                } else {
                    输出.push_back(字符);
                }
        }
    }
    return 输出;
}

}  // namespace 迅捷搜::公共
