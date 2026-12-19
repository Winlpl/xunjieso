// SQL/AST工具.cpp
#include "AST工具.h"

#include "常量数值.h"

namespace 迅捷搜::SQL::AST {

const JSON值 *取对象(const JSON值 *值, std::string_view 键) {
    return (值 != nullptr && 值->类型 == JSON类型::对象) ? 值->取(键) : nullptr;
}

const JSON值 *取数组元素(const JSON值 *数组, std::size_t 位) {
    if (数组 == nullptr || 数组->类型 != JSON类型::数组 || 位 >= 数组->数组.size()) {
        return nullptr;
    }
    return &数组->数组[位];
}

int 取位置(const JSON值 *节点) {
    if (节点 == nullptr || 节点->类型 != JSON类型::对象) return -1;
    const JSON值 *loc = 节点->取("location");
    if (loc != nullptr && loc->类型 == JSON类型::数字) {
        return static_cast<int>(loc->数字);
    }
    // 旧源 错误位置回退链：lexpr → arg → testexpr → args[0]。
    for (const char *键 : {"lexpr", "arg", "testexpr"}) {
        if (const JSON值 *子 = 节点->取(键); 子 != nullptr) {
            const int 子位置 = 取位置(子);
            if (子位置 >= 0) return 子位置;
        }
    }
    if (const JSON值 *args = 节点->取("args");
        args != nullptr && args->类型 == JSON类型::数组 && !args->数组.empty()) {
        const int 子位置 = 取位置(&args->数组[0]);
        if (子位置 >= 0) return 子位置;
    }
    return -1;
}

std::string_view 取函数名末段(const JSON值 *funcCall) {
    const JSON值 *名 = 取对象(funcCall, "funcname");
    if (名 == nullptr || 名->类型 != JSON类型::数组 || 名->数组.empty()) {
        return {};
    }
    const JSON值 *末 = 取对象(&名->数组.back(), "String");
    return (末 != nullptr) ? 末->取文本("sval") : std::string_view{};
}

bool 取常量整数(const JSON值 *常量节点, std::int64_t &值) {
    const JSON值 *iv = 取对象(常量节点, "ival");
    if (iv != nullptr) {
        const JSON值 *数 = 取对象(iv, "ival");
        // libpg_query protobuf JSON 省略零值字段：整数 0 输出 {"ival":{}}，内层缺失即 0。
        值 = (数 != nullptr && 数->类型 == JSON类型::数字)
                 ? static_cast<std::int64_t>(数->数字)
                 : 0;
        return true;
    }
    const JSON值 *fv = 取对象(常量节点, "fval");
    if (fv != nullptr) {
        const JSON值 *文本 = 取对象(fv, "fval");
        if (文本 != nullptr && 文本->类型 == JSON类型::字符串 && !文本->字符串.empty()) {
            // 超出 int32 的整数字面量在 PG AST 里落成 fval（十进制文本）；按 int64
            // 精确解析，浮点记法只接受整值，1.9 这类拒绝，不静默截断。
            return 解析整值文本(文本->字符串, 值);
        }
    }
    return false;
}

const JSON值 *取函数参数(const JSON值 *函数节点, std::size_t 序号) {
    const JSON值 *args = 取对象(函数节点, "args");
    if (args == nullptr || args->类型 != JSON类型::数组 || args->数组.size() <= 序号) {
        return nullptr;
    }
    return &args->数组[序号];
}

std::string_view 取sval(const JSON值 &值) {
    const JSON值 *串 = 值.取("String");
    if (串 == nullptr) return {};
    return 串->取文本("sval");
}

int 比不区分(std::string_view 甲, std::string_view 乙) {
    const std::size_t 短 = 甲.size() < 乙.size() ? 甲.size() : 乙.size();
    for (std::size_t i = 0; i < 短; ++i) {
        const unsigned char a = static_cast<unsigned char>(甲[i]);
        const unsigned char b = static_cast<unsigned char>(乙[i]);
        const int ca = (a >= 'A' && a <= 'Z') ? (a + 32) : a;
        const int cb = (b >= 'A' && b <= 'Z') ? (b + 32) : b;
        if (ca != cb) return ca < cb ? -1 : 1;
    }
    if (甲.size() == 乙.size()) return 0;
    return 甲.size() < 乙.size() ? -1 : 1;
}

}  // namespace 迅捷搜::SQL::AST
